/* test_pc_fx_emitters.c -- the emitters' way from the game's memory to a packet and into job 203's list, without the game and
 * without a GPU (pc_fx_emitters.c, libs/video/pc_fx.c, native_jobs/job201_fx.c, job203.c are the real ones). A small effects
 * manager made up here steps nodes that are born, follow a moving parent, go out of view, die, pause; the "GPU" keeps each
 * slot's particles, checks every packet against them and sends measurements back.
 *   test_pc_fx_emitters.py builds and runs it (some seconds). Exit 0 = every check passed. */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#undef far
#undef near
#include "../pc_fx_emitters.c"
#include "../../spurs/wws_njob.h"
#include "../../../include/ps3emu/ps3_pcr.h"

typedef uint32_t u32;
uint8_t* vm_base;
unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n) { (void)ea; (void)n; }
void ppu_lean_st32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
static unsigned long long s_ahead;
unsigned long long ps3_ms_now(void) { return GetTickCount64() + s_ahead; }
int wws_nmod_enabled(int m) { (void)m; return 1; }
int wws_nmod_mode(void) { return 1; }
static int s_lists = 1;
int rsx_pcr_lists_on(void) { return s_lists; }
static int s_bad;
#define CHECK(c, ...) do { if (!(c)) { if (s_bad++ < 20) { printf("[FAIL] %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

/* ---- the guest ---------------------------------------------------------------------------------------------------------------- */
#define TOP      0x03000000u
#define VTABLE   0x00943B28u
#define CODE_CLASS 0x00111110u
#define SPARE    0x01000000u                          /* where the test's own things are */
#define POOL     0x01800000u                          /* a frame's memory, two halves */
#define ARRAY    0x01700000u                          /* the RSX's own memory; the corners are in it, as the game has them (recorded: 0x0F2EB500, 4 a
                                                       * sprite, and 0x0F2EB540, 12 a sprite, bit 31 clear, main memory + 0xBFB00000) */
#define CORNER0  0x0000B500u
#define CORNER1  0x0000B540u
#define DELTA    0xBFB00000u
uint32_t cellGcmResolveLocated(int local, uint32_t offset) { return local ? ARRAY + offset : 0; }
static void P(u32 ea, u32 v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
static void PFl(u32 ea, float f) { u32 v; memcpy(&v, &f, 4); P(ea, v); }
static void P16g(u32 ea, u32 v) { vm_base[ea] = (uint8_t)(v >> 8); vm_base[ea + 1] = (uint8_t)v; }
static u32 s_spare = SPARE, s_pool, s_flip;
static u32 take(u32 n) { const u32 a = s_spare; s_spare += (n + 15u) & ~15u; if (s_spare > ARRAY) { printf("spare\n"); exit(2); } return a; }
static u32 pool(u32 n) { const u32 a = POOL + s_flip * 0x400000u + s_pool; s_pool += (n + 15u) & ~15u; if (s_pool > 0x400000u) { printf("pool\n"); exit(2); } return a; }
static u32 s_rng = 1;
static float rnd(float a, float b) { s_rng = s_rng * 1664525u + 1013904223u; return a + (b - a) * (float)(s_rng >> 8) / 16777216.0f; }
static u32 ri(u32 n) { return (u32)rnd(0, (float)n) % n; }
static u32 f2h(float x) { u32 b; memcpy(&b, &x, 4); const u32 m = b >> 16 & 0x7FFF; if (m < 0x3800) return 0; return (m > 0x477F ? 0x7BFF : (b - 0x38000000u) >> 13 & 0x7FFF) | (b >> 16 & 0x8000); }
static float h2f(u32 h) { const u32 m = h & 0x7FFF; u32 v = (h & 0x8000) << 16 | (m ? (m << 13) + 0x38000000u : 0); float f; memcpy(&f, &v, 4); return f; }

/* ---- hooks and guest functions ---------------------------------------------------------------------------------------------------- */
int ppu_hook_exists(uint32_t a) { (void)a; return 1; }
ppu_hook_fn ppu_hook_get(uint32_t a) { (void)a; return NULL; }
int ppu_hook_set(uint32_t a, ppu_hook_fn f) { (void)a; (void)f; return 1; }
void ppu_hook_call(struct ppu_context* c, ppu_hook_body b) { b(c); }
static u32 s_class5, s_class1, s_worlds;
static ppu_context s_c0;                              /* the main thread's; the game's code is never given another (g_active_ctx) */
#define SAME(c) CHECK((c) == &s_c0, "the game was called with a copy of the context")
static void g_class(ppu_context* c) { SAME(c); c->gpr[3] = s_class5; }
static void g_planes(ppu_context* c)
{
    SAME(c);
    P((u32)c->gpr[4], 1);
    const u32 o = (u32)c->gpr[5]; PFl(o, 0); PFl(o + 4, 1); PFl(o + 8, 0); PFl(o + 12, 0);
}
static void g_motion(ppu_context* c) { SAME(c); const u32 o = (u32)c->gpr[5]; for (u32 k = 0; k < 16; k++) PFl(o + 4 * k, k % 5 == 0 ? 1.0f : k == 12 ? 200.0f : 0.0f); }
static void g_class1(ppu_context* c) { SAME(c); c->gpr[3] = s_class1; }
static void g_world(ppu_context* c)                   /* (r3 where, r4 object) */
{
    SAME(c); s_worlds++;
    const u32 o = (u32)c->gpr[3], m = R32((u32)c->gpr[4] + 0xF8u) + 64u;
    for (u32 k = 0; k < 16; k++) P(o + 4 * k, R32(m + 4 * k));
}
void* ps3_module_ppu_fn(uint32_t a) { return a == CODE_CLASS ? (void*)g_class : a == CODE_CLASS + 4 ? (void*)g_class1 : a == 0x2BFE5C ? (void*)g_planes : a == 0x2C1B20 ? (void*)g_motion : a == 0x4AB55C ? (void*)g_world : NULL; }

/* ---- the world clock: one parent for each tier ------------------------------------------------------------------------------------- */
static u32 s_parent[4]; static int s_par_due[4]; static float s_dt; static int s_enter;
static const int kEvery[4] = { 0, 48, 96, 192 }; static int32_t s_par_last[4];
static int par(u32 o) { for (int k = 0; k < 4; k++) if (s_parent[k] == o) return k; return -1; }
int wc_on(void) { return 1; }
int wc_tier(uint32_t o) { const int k = par(o); return k < 0 ? 0 : k; }
int wc_peek(uint32_t o) { const int k = par(o); return k < 0 || s_par_due[k]; }
uint32_t wc_serial(uint32_t o) { return par(o) >= 0; }
void wc_enter(float dt) { CHECK(dt > 0 && dt <= 0.25f, "wc_enter %g", dt); CHECK(!s_enter, "nested"); s_enter = 1; PFl(CLOCK + 8, dt); }
void wc_leave(void) { CHECK(s_enter, "not entered"); s_enter = 0; PFl(CLOCK + 8, s_dt); }
uint32_t pcb_clock(uint32_t n) { return n; }
static int s_blend_on;
int pcb_drawn_matrix(uint32_t node, int32_t joint, float m[4][4])
{
    if (!s_blend_on) return 0;
    const mat a = load_mat(R32(node + 0xF8u) + 64u * (u32)(joint + 1));
    memcpy(m, a.m, sizeof a.m); m[3][0] += 1.0f;
    return 1;
}

/* ---- job 203 --------------------------------------------------------------------------------------------------------------------- */
extern const wws_nmod wws_nmod_203;
volatile int g_pc_fp_body;                                /* pc_fp.c: not from his eyes here */
float pc_fp_glow(const float at[3], uint32_t def, int hangs) { (void)at; (void)def; (void)hangs; return 1.0f; }
typedef struct { u32 handle, start, end; } drawn;
static drawn s_draw[8192]; static u32 s_ndraw, s_plain;
uint32_t rsx_pcr_list_submit_fin(const uint32_t* o, uint32_t n, uint32_t nd, const uint32_t (*loc)[3], const uint32_t* fin, uint32_t nf)
{
    (void)loc; (void)fin; (void)nf;
    u32 k = 0, seen = 0;
    while (k < n) {
        const u32 op = o[k] >> 24, len = o[k] & 0xFFFFFFu;
        if (op == PCR_OP_END) break;
        if (op == PCR_OP_FX) { CHECK(len == 2, "op size"); s_draw[s_ndraw++ & 8191u] = (drawn){ o[k + 1], o[k + 2] & 0xFFFF, o[k + 2] >> 16 }; seen++; }
        if (op == PCR_OP_DRAWX) { seen++; s_plain++; }
        k += 1 + len;
    }
    CHECK(seen == nd, "draws %u of %u", seen, nd);
    return 7;
}
static const uint8_t* j_read(wws_njob* j, uint32_t ea, uint32_t n) { (void)j; return ea >= 0x10000u && (uint64_t)ea + n <= TOP ? vm_base + ea : NULL; }
static void j_put(wws_njob* j, uint32_t ea, const uint8_t* s, uint32_t n, const uint8_t* dc) { (void)j; (void)dc; CHECK(ea + n <= TOP, "put %X", ea); memcpy(vm_base + ea, s, n); }
static uint32_t j_add(wws_njob* j, uint32_t ea, uint32_t v) { (void)j; const u32 o = R32(ea); P(ea, o + v); return o; }

/* ---- the "GPU" -------------------------------------------------------------------------------------------------------------------- */
typedef struct { float x[3], v[3]; int32_t born, death; int on; } part;    /* x: at the emitter's last tick, or its birth */
typedef struct { u32 gen; part p[FXG_SLOT]; } gslot;
static gslot s_gpu[PC_FX_SLOTS];
static uint32_t s_rb[8][PC_FX_SLOTS * FXG_RB_WORDS]; static u32 s_rbn[8], s_rbw, s_rbr;
static u32 s_packets, s_births, s_poison;
static int32_t s_born_at[200000]; static u32 s_nwatch; static uint32_t s_watch_slot = ~0u;
static void gpu(const pc_fx_packet* p)
{
    s_packets++;
    u32* rb = s_rb[s_rbw & 7u]; s_rbn[s_rbw & 7u] = p->n_em;
    const int32_t now = p->g.misc[0];
    for (u32 n = 0; n < p->n_em; n++) {
        const fxg_em* e = &p->em[n];
        const u32 i = e->a[0], gen = e->c[3] >> 16;
        gslot* s = &s_gpu[i];
        CHECK(p->where[i] == n, "where");
        if (s->gen != gen) { memset(s, 0, sizeof *s); s->gen = gen; }
        for (u32 k = 0; k < FXG_SLOT; k++) if (s->p[k].on && s->p[k].death <= now) s->p[k].on = 0;
        for (u32 b = 0; b < e->b[0]; b++) {
            const uint32_t* w = p->data + e->b[1] + b * FXG_BIRTH_WORDS;
            part* q = &s->p[w[8] & 511u];
            CHECK(w[8] < FXG_SLOT, "place %u", w[8]);
            CHECK(!q->on, "slot %u: a new particle on a living one (%u), death %d now %d", i, w[8], q->death, now);
            for (int c = 0; c < 3; c++) q->x[c] = asf(w[c]);
            q->v[0] = h2f(w[4] & 0xFFFF); q->v[1] = h2f(w[5] >> 16); q->v[2] = h2f(w[5] & 0xFFFF);
            q->born = (int32_t)w[3]; q->death = q->born + (int32_t)(h2f(w[4] >> 16) * 1440.0f + 0.5f); q->on = 1;
            s_births++;
            if (i == s_watch_slot && s_nwatch < 200000) s_born_at[s_nwatch++] = q->born;
        }
        float lo[3] = { 1e39f, 1e39f, 1e39f }, hi[3] = { -1e39f, -1e39f, -1e39f }, dn = 1e30f, df = 0; u32 alive = 0;
        for (u32 k = 0; k < FXG_SLOT; k++) {
            const part* q = &s->p[k];
            const int listed = e->mask[k >> 7][k >> 5 & 3u] >> (k & 31u) & 1u;
            CHECK(listed == q->on, "slot %u place %u: listed %d, lives %d", i, k, listed, q->on);
            if (k >= e->a[1]) CHECK(!listed, "above the highest");
            if (!q->on || q->born > now) continue;
            const int32_t last = (int32_t)e->c[2];
            const float t = (float)(now - (last > q->born ? last : q->born)) / 1440.0f; float x[3], d = 0;
            for (int c = 0; c < 3; c++) { x[c] = s->p[k].x[c] += q->v[c] * t; if (x[c] < lo[c]) lo[c] = x[c]; if (x[c] > hi[c]) hi[c] = x[c]; }
            for (int r = 0; r < 3; r++) { const float y = e->lm[r][0] * x[0] + e->lm[r][1] * x[1] + e->lm[r][2] * x[2] + e->lm[r][3] - p->g.eye[r]; d += y * y; }
            if (d < dn) dn = d; if (d > df) df = d;
            alive++;
        }
        uint32_t* r = rb + n * FXG_RB_WORDS;
        r[0] = e->c[3]; r[1] = (e->a[2] >> 8 & FXG_NODRAW) ? 0 : alive;
        for (int c = 0; c < 3; c++) { r[2 + c] = asu(lo[c]); r[5 + c] = asu(hi[c]); }
        r[8] = asu(dn); r[9] = asu(df); r[10] = alive; r[11] = (uint32_t)p->g.misc[1];
        if (s_poison && !ri(5)) r[2 + ri(8)] = ri(2) ? 0x7FC00000u : 0xFF800000u;
    }
    s_rbw++;
}
static void draw_thread(void)                         /* a frame's draws, then its end */
{
    for (u32 k = 0; k < s_ndraw; k++) {
        const pc_fx_packet* p;
        while ((p = pc_fx_next(s_draw[k].handle)) != NULL) { gpu(p); pc_fx_packet_done(p->serial); }
        CHECK(pc_fx_current(s_draw[k].handle), "handle %08X is not the last packet's", s_draw[k].handle);
    }
    const pc_fx_packet* p;
    while ((p = pc_fx_next(0)) != NULL) { gpu(p); pc_fx_packet_done(p->serial); }
    while (s_rbw - s_rbr > 2u) { pc_fx_results(s_rb[s_rbr & 7u], s_rbn[s_rbr & 7u]); s_rbr++; }
}

/* ---- the game's effects -------------------------------------------------------------------------------------------------------------- */
#define MAXN 700
typedef struct { u32 node, owner, def; float rate, acc, end; double at[3]; int live; } fx;
static fx s_fx[MAXN]; static int s_nfx;
static u32 s_free_node[MAXN], s_nfree_node, s_free_em[8192], s_nfree_em, s_number, s_em_live;
static double s_time; static int32_t s_tick = 1000000; static u32 s_cpu_updates, s_born_cpu, s_born_all, s_steps;
static void sf(u32 def, u32 so, float f) { PFl(def + (so < 0x1E0u ? so - 0x130u : so - 0xB0u), f); }
static void si(u32 def, u32 so, u32 v) { P(def + (so < 0x1E0u ? so - 0x130u : so - 0xB0u), v); }
static void s3(u32 def, u32 so, float a, float b, float c) { sf(def, so, a); sf(def, so + 4, b); sf(def, so + 8, c); }
static u32 make_def(u32 type)
{
    const u32 d = take(0x300);
    s3(d, 0x140, -10, -10, -10); s3(d, 0x14C, 10, 10, 10); s3(d, 0x158, 0, 1, 0);
    s3(d, 0x164, 0.5f, 1, 0); s3(d, 0x170, 1, 0, 0); sf(d, 0x17C, 3000); sf(d, 0x180, 6000);
    sf(d, 0x184, 100); sf(d, 0x188, 400); sf(d, 0x18C, 0); sf(d, 0x190, 0.3f); sf(d, 0x194, -0.4f); sf(d, 0x198, 0.6f);
    sf(d, 0x19C, 0.4f); sf(d, 0x1A0, 1.5f); sf(d, 0x1A4, 0.4f); sf(d, 0x1A8, 1.2f); sf(d, 0x1AC, 5); sf(d, 0x1B0, 300);
    si(d, 0x1B4, type & 1); sf(d, 0x1C0, 1); sf(d, 0x1C4, 1);
    s3(d, 0x1E0, 0.8f, 0.5f, 0.2f); if (type == 2) si(d, 0x1E8, 1);
    si(d, 0x1EC, 1);
    for (u32 s = 0; s < 4; s++) for (u32 k = 0; k < 4; k++) { sf(d, 0x1F0 + 32 * s + 8 * k, k == 3 ? 1.0f : 0.33f * (float)k); si(d, 0x1F4 + 32 * s + 8 * k, 0x80402080u); }
    sf(d, 0x270, 1); si(d, 0x274, type); vm_base[d + 0x27C - 0xB0] = 4; vm_base[d + 0x27D - 0xB0] = 0x80;
    s3(d, 0x280, 0.5f, 1, 0.5f); s3(d, 0x28C, 0.2f, 0.6f, 0); sf(d, 0x298, 1); sf(d, 0x29C, 1);
    s3(d, 0x2A0, -0.5f, 0, 0); s3(d, 0x2AC, 0.9f, -0.5f, 0); s3(d, 0x2B8, -0.1f, 0.3f, 0); sf(d, 0x2C4, -0.2f); sf(d, 0x2C8, 0.2f); s3(d, 0x2CC, 0.2f, 0.5f, 0);
    PFl(d + 0xBC, -300); PFl(d + 0xDC, -0.5f); PFl(d + 0xC4 + 4, 1); PFl(d + 0xE0, type == 3 ? 2.0f : 0.0f);
    P(d + 0xEC, type & 1); PFl(d + 0x21C, type == 4 ? 1.0f : 0.0f);
    vm_base[d + 0x262] = type == 1;
    vm_base[d + 0x249] = type == 5;                   /* the shape: also + 25 of the look at + 0x230 */
    P(d + 0x230 + 28, 0); P(d + 0x230 + 32, 1); PFl(d + 0x230, 1);
    return d;
}
static u32 em_new(u32 node)
{
    const u32 e = s_nfree_em ? s_free_em[--s_nfree_em] : take(0x160);
    memset(vm_base + e, 0, 0x160);
    P(e + 0x150, ++s_number); P(e + 0x128, node); vm_base[e + 0x138] = 0xFF;
    const u32 h = R32(node + 0x60);
    if (h) P(h + 0x124, e);
    P(e + 0x120, h); P(node + 0x60, e);
    s_em_live++;
    return e;
}
static void body_free(ppu_context* c) { (void)c; }
static void em_free(ppu_context* c, u32 node, u32 e)
{
    const u32 n = R32(e + 0x120), p = R32(e + 0x124);
    if (p) P(p + 0x120, n); else P(node + 0x60, n);
    if (n) P(n + 0x124, p);
    c->gpr[3] = e; hook_free(c, body_free);
    s_free_em[s_nfree_em++] = e; s_em_live--;
}
static fx* fx_of(u32 node) { for (int k = 0; k < s_nfx; k++) if (s_fx[k].live && s_fx[k].node == node) return &s_fx[k]; return NULL; }
static void body_update(ppu_context* c)               /* the CPU's: straight lines, in job 201's own records */
{
    const u32 node = (u32)c->gpr[3];
    s_cpu_updates++;
    for (u32 e = R32(node + 0x60), n; e; e = n) {
        n = R32(e + 0x120);
        CHECK(R32(e + 0x108) < PC_FX_HANDLE || !alive(e), "a buffer of ours in the CPU's update");
        if (!alive(e)) { em_free(c, node, e); continue; }
        const u32 b = R16(e + 0xD4);
        s_born_cpu += b;
        fx* f = fx_of(node);
        const u32 had = R32(e + 0xD0), from = R32(e + 0x12C), to = pool(32 * (had + b) + 16);
        u32 n1 = 0;
        for (u32 k = 0; k < had; k++) {
            memcpy(vm_base + to + 32 * n1, vm_base + from + 32 * k, 32);
            const u32 q = to + 32 * n1, h[2] = { R32(q + 16), R32(q + 20) };
            if ((int32_t)R32(q + 12) + (int32_t)(h2f(h[0] >> 16) * 1440.0f + 0.5f) <= s_tick) continue;
            const float v[3] = { h2f(h[0] & 0xFFFF), h2f(h[1] >> 16), h2f(h[1] & 0xFFFF) };
            for (u32 x = 0; x < 3; x++) PFl(q + 4 * x, RF(q + 4 * x) + v[x] * s_dt);
            n1++;
        }
        for (u32 k = 0; k < b; k++, n1++) {
            const u32 q = to + 32 * n1;
            for (u32 x = 0; x < 3; x++) PFl(q + 4 * x, (float)f->at[x]);
            P(q + 12, (u32)s_tick); P(q + 16, f2h(rnd(0.4f, 1.5f)) << 16 | f2h(rnd(-300, 300))); P(q + 20, f2h(rnd(-300, 300)) << 16 | f2h(rnd(-300, 300)));
            P(q + 24, f2h(1) << 16); P(q + 28, 0);
        }
        P(e + 0x12C, to);
        P(e + 0xD0, n1); P(e + 0xD4, 0); P(e + 0x134, 0);
        const u32 v = pool(36 * R32(e + 0xD0)); for (u32 k = 0; k < R32(e + 0xD0); k++) for (u32 q = 0; q < 3; q++) PFl(v + 36 * k + 4 * q, (float)f->at[q]);
        P(e + 0x108, v); P(e + 0x104, R32(e + 0xD0)); PFl(e + 0x10C, 100); PFl(e + 0x110, 10000);
    }
    c->gpr[3] = R32(node + 0x60) != 0;
}
static int s_local;                                   /* births in the owner's own space (+ 0xF8 = 0) */
static void body_step(ppu_context* c)
{
    const u32 node = (u32)c->gpr[3], flags = (u32)c->gpr[4], o1 = (u32)c->gpr[5], o2 = (u32)c->gpr[6];
    fx* f = fx_of(node);
    s_steps++;
    P(BUDGET, R32(BUDGET) + 1);
    const float dt = RF(CLOCK + 8);
    int alive_script = s_time < f->end;
    if (alive_script) f->acc += f->rate * dt;
    int n = (int)f->acc; f->acc -= (float)n;
    while (n > 0) {
        u32 e = 0;
        for (u32 q = R32(node + 0x60); q; q = R32(q + 0x120)) if (alive(q) < 451) { e = q; break; }
        if (!e) e = em_new(node);
        const int room = 451 - (int)alive(e), m = n < room ? n : room;
        const u32 b = pool(0x100);
        memset(vm_base + b, 0, 0x100);
        for (u32 k = 0; k < 4; k++) { PFl(b + 20 * k, 1); PFl(b + 0x40 + 20 * k, 1); PFl(b + 0x80 + 20 * k, 1); }
        for (u32 k = 0; k < 3; k++) PFl(b + 0x30 + 4 * k, (float)f->at[k]);
        PFl(b + 0xE4, dt / (float)n); PFl(b + 0xF4, 1.1f); vm_base[b + 0xF8] = !s_local;
        P(e + 0x134, b); P16g(e + 0xD4, R16(e + 0xD4) + (u32)m);
        s_born_all += (u32)m; n -= m;
    }
    c->gpr[3] = node; hook_update(c, body_update);
    vm_base[o1] = (uint8_t)c->gpr[3]; vm_base[o2] = (uint8_t)alive_script;
    if (!vm_base[o1] && !alive_script && (flags & 2)) {
        while (R32(node + 0x60)) em_free(c, node, R32(node + 0x60));
        f->live = 0; s_free_node[s_nfree_node++] = node;
    }
}
static void body_frame(ppu_context* c)
{
    (void)c;
    P(MANAGER + 0x1B0, (u32)s_tick); PFl(MANAGER + 0x1B4, s_dt);
}
static u32 s_batch_ea; static u32 s_wrong_parts, s_whole_draws, s_split_draws, s_seen_ours, s_seen_cpu;
static void body_view(ppu_context* c)                 /* 0x2C488C for every node, then job 203 */
{
    (void)c;
    const u32 H = s_batch_ea; u32 n = 0;
    static u32 who[4096]; u32 nw = 0;
    memset(vm_base + H, 0, 0x200);
    for (int k = 0; k < s_nfx; k++) {
        if (!s_fx[k].live) continue;
        for (u32 e = R32(s_fx[k].node + 0x60), nx; e; e = nx) {
            nx = R32(e + 0x120);
            if (!alive(e)) { em_free(c, s_fx[k].node, e); continue; }
            if (!R32(e + 0x104) || !R32(e + 0x108) || n >= 1500) continue;
            if (R32(e + 0x108) >= PC_FX_HANDLE) {
                s_seen_ours++;
                if (pc_fx_there(R32(e + 0x108))) who[nw++] = R32(e + 0x108);
                for (u32 q = 0; q < 6; q++) CHECK(fabsf(RF(e + 4 * q)) < 1e9f, "a box that is none");
                CHECK(RF(e + 0x110) >= RF(e + 0x10C) && RF(e + 0x10C) >= 0, "distances");
            } else s_seen_cpu++;
            const u32 b = H + 0x200 + 32 * n++;
            P(b, R32(e + 0x110)); P(b + 4, R32(e + 0x10C)); P(b + 8, R32(e + 0x150)); P(b + 12, R32(e + 0x108));
            P16g(b + 16, R32(e + 0x104)); P16g(b + 18, 0); P(b + 20, s_fx[k].def + 0x230); P(b + 24, SPARE + 0x100 * (1 + (n & 3)));
        }
    }
    if (!n) return;
    P(H + 188, 16); P(H + 180, 0);
    for (u32 o = 364; o < 380; o += 2) P16g(H + o, 0xFFFF);
    memcpy(vm_base + H + 400, vm_base + CORNERS, 16);   /* (the job's list has the manager's part of its header itself) */
    for (u32 k = 0; k < 4; k++) P(H + 384 + 4 * k, R32(MANAGER + 0x90 + 0x110 + 4 * k));
    const u32 ring = pool(0x40000 + 64), cur = pool(16), link = pool(16), list = pool(64), par_ = pool(16);
    P(cur, (ring + 127) & ~127u); P(H + 416, cur); P(H + 420, DELTA); P(H + 424, ring + 0x40000 & ~127u);
    P(par_, n); P(par_ + 4, link); P(par_ + 8, 0x100);
    const u32 all = 0x200 + 32 * n; u32 at = 0, lo = 0;
    for (; at < all; at += 0x4000, lo += 8) { P(list + lo, all - at < 0x4000 ? all - at : 0x4000); P(list + lo + 4, H + at); }
    wws_njob nj; memset(&nj, 0, sizeof nj);
    nj.module = 203; nj.read = j_read; nj.put = j_put; nj.atomic_add = j_add; nj.params = vm_base + par_; nj.params_len = 16;
    nj.buf[1].used = nj.buf[1].load = nj.buf[1].list = 1; nj.buf[1].ea = list; nj.buf[1].size = lo;
    s_ndraw = 0;
    const int r = wws_nmod_203.run(&nj);
    CHECK(r == 1, "job 203: %d fallback %X", r, nj.fallback);
    /* each emitter that is there: its parts 0 .. 17, in order, once */
    if (s_lists)
        for (u32 k = 0; k < nw; k++) {
            u32 next = 0, cuts = 0;
            for (u32 q = 0; q < s_ndraw; q++) if (s_draw[q].handle == who[k]) { if (s_draw[q].start != next || s_draw[q].end <= next) s_wrong_parts++; next = s_draw[q].end; cuts++; }
            if (next != PC_FX_WHOLE) s_wrong_parts++;
            if (cuts > 1) s_split_draws++; else s_whole_draws++;
        }
}

static void body_none(ppu_context* c) { (void)c; }
static int add(u32 def, float rate, float seconds, int hidden, int tier)
{
    int k = 0; while (k < s_nfx && s_fx[k].live) k++;
    if (k == MAXN) return -1;
    if (k == s_nfx) s_nfx++;
    fx* f = &s_fx[k];
    const u32 node = s_nfree_node ? s_free_node[--s_nfree_node] : take(0x100), owner = take(0x200);
    memset(vm_base + node, 0, 0x100); memset(vm_base + owner, 0, 0x200);
    *f = (fx){ node, owner, def, rate, 0, (float)s_time + seconds, { 150000 + rnd(-3000, 3000), 3000 + rnd(-300, 300), -80000 + rnd(-3000, 3000) }, 1 };
    if (hidden) f->at[0] -= 200000;
    if (tier >= 0) { P(owner + 0x180, s_parent[tier]); P(owner + 0x184, 0); }
    if (tier >= 0) for (u32 q = 0; q < 3; q++) f->at[q] = RF(R32(s_parent[tier] + 0xF8) + 64 + 48 + 4 * q) + rnd(-100, 100);
    P(node, VTABLE); P(node + 0x14, def); P(node + 0x34, owner); P(node + 0x3C, (u32)s_tick);
    return k;
}
static void one_frame(int32_t ticks, int late)
{
    ppu_context* c = &s_c0;
    c->thread_id = 1; c->gpr[1] = 0x02F00000u; c->gpr[2] = TOC;
    s_flip ^= 1; s_pool = 0;
    s_tick += ticks; s_dt = (float)ticks / 1440.0f; s_time += s_dt;
    static u32 stamp; P(CLOCK + 0xE4, ++stamp); P(CLOCK + 4, (u32)s_tick); PFl(CLOCK + 8, s_dt);
    for (int k = 0; k < 4; k++) { s_par_due[k] = s_tick - s_par_last[k] >= kEvery[k]; if (s_par_due[k]) { s_par_last[k] = s_tick; const u32 m = R32(s_parent[k] + 0xF8) + 64 + 48; PFl(m, RF(m) + 40); } }
    if (late) draw_thread();                          /* the last frame's draws, only now */
    P(BUDGET, 0); P(BUDGET + 4, 0); P(BUDGET + 8, 0x80000000u); P(BUDGET + 12, 0);
    c->gpr[3] = MANAGER; hook_frame(c, body_frame);
    c->gpr[3] = MANAGER; hook_frame(c, body_frame);   /* (the next actor's) */
    for (int k = 0; k < s_nfx; k++) {
        if (!s_fx[k].live) continue;
        if (!ticks) { c->gpr[3] = s_fx[k].node; hook_idle(c, body_free); continue; }
        c->gpr[3] = s_fx[k].node; c->gpr[4] = 3; c->gpr[5] = 0x02F00070u; c->gpr[6] = 0x02F00071u;
        hook_step(c, body_step);
        CHECK(!s_enter && RF(CLOCK + 8) == s_dt, "the clock was not given back");
    }
    CHECK((u32)c->gpr[1] == 0x02F00000u, "the stack");
    static ppu_context was;
    c->gpr[3] = 1; c->lr = 0x47D000; was = *c;
    hook_view(c, body_none);
    CHECK(!memcmp(&was, c, sizeof was), "the view's registers were not given back");
    body_view(c);
    if (!late) draw_thread();
}
static int by_int(const void* a, const void* b) { const int32_t x = *(const int32_t*)a, y = *(const int32_t*)b; return x < y ? -1 : x > y; }

static uint8_t s_look[16];                           /* the camera's direction, away while there is no view */
static void view_off(void) { memcpy(s_look, vm_base + MANAGER + 0x90 + 0xF0, 16); memset(vm_base + MANAGER + 0x90 + 0xF0, 0, 16); }
static void view_on(void) { memcpy(vm_base + MANAGER + 0x90 + 0xF0, s_look, 16); }

int main(void)
{
    SetEnvironmentVariableA("PS3_PC_FXGPU_CHECK", "1"); _putenv("PS3_PC_FXGPU_CHECK=1");
    vm_base = VirtualAlloc(0, 0x100000000ull, MEM_RESERVE, PAGE_READWRITE);
    if (!vm_base || !VirtualAlloc(vm_base + 0x10000, TOP - 0x10000, MEM_COMMIT, PAGE_READWRITE)) return 2;
    memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    take(0x1000);
    /* the class of particle nodes, and one with joints */
    const u32 d1 = take(16), d2 = take(16), vt2 = take(0x100);
    P(VTABLE + 0x30, d1); P(d1, UPDATE); P(vt2 + 0x10, d2); P(d2, CODE_CLASS);
    const u32 d3 = take(16), vt3 = take(0x100); P(vt3 + 0x10, d3); P(d3, CODE_CLASS + 4);      /* a class without joints: the first parent's */
    s_class5 = take(16); P(s_class5 + 4, 10); s_class1 = take(16); P(s_class1 + 4, 1);
    for (int k = 0; k < 4; k++) {
        s_parent[k] = take(0x200); P(s_parent[k], k ? vt2 : vt3);
        const u32 m = take(256); P(s_parent[k] + 0xF8, m);
        for (u32 q = 0; q < 2; q++) { for (u32 r = 0; r < 4; r++) PFl(m + 64 * q + 20 * r, 1); PFl(m + 64 * q + 48, 150000.0f + 500.0f * (float)k); PFl(m + 64 * q + 52, 3000); PFl(m + 64 * q + 56, -80000); }
    }
    const float corner[4][4] = { { -0.5f, -0.5f, 0, 0 }, { 0.5f, -0.5f, 1, 0 }, { 0.5f, 0.5f, 1, 1 }, { -0.5f, 0.5f, 0, 1 } };
    s_batch_ea = take(0x200 + 32 * 1600);
    /* the view: everything with x > 0 */
    #define S (MANAGER + 0x90)
    for (u32 k = 0; k < 16; k++) PFl(S + 0x10 + 4 * k, k % 5 == 0 ? 1.0f : 0.0f);
    PFl(S + 8, 1); PFl(S + 0x74, 1); PFl(S + 0xE0 + 4, 1); PFl(S + 0xF0 + 8, 1);
    for (u32 p = 0; p < 4; p++) PFl(S + 0xA0 + 16 * p, 1);
    PFl(S + 0x110, 150000); PFl(S + 0x114, 3500); PFl(S + 0x118, -90000);

    pc_fx_install();
    pc_fx_gpu_set(1);
    u32 def[6]; for (u32 t = 0; t < 6; t++) def[t] = make_def(t);
    pc_fx_stats st;

    /* 1. fires that never end, from before anything is ready: the corners' addresses, then the corners, then the view, then the
     * compute pass come one after the other; each time the reason is counted, and in the end they come over with what they have */
    {
        static const u32 want[5] = { Y_CORNERS0, Y_CORNERS0, Y_VIEW, Y_PASS, Y_REFUSED };
        view_off();
        for (int k = 0; k < 30; k++) add(def[k & 1 ? 5 : 0], 300, 100, 0, -1);
        for (int stage = 0; stage < 5; stage++) {
            if (stage == 1) { P(CORNERS, CORNER0); P(CORNERS + 4, 4); P(CORNERS + 8, CORNER1); P(CORNERS + 12, 12); P(CORNERS + 0x14, DELTA); }
            if (stage == 2) for (u32 k = 0; k < 16; k++) for (u32 q = 0; q < 4; q++) PFl(ARRAY + CORNER0 + 16 * k + 4 * q, corner[k & 3][q] * (k > 3 ? (float)(k / 4) : 1.0f));
            if (stage == 3) { view_on(); pc_fx_gpu_set(0); }
            if (stage == 4) { pc_fx_gpu_set(1); pc_fx_refused(); }
            uint64_t w0[Y_N]; memcpy(w0, s_why, sizeof w0);
            for (int f = 0; f < 60; f++) one_frame(24, 0);
            for (u32 y = 1; y < Y_N; y++) CHECK((s_why[y] > w0[y]) == (y == want[stage] || (y == Y_CORNERS1 && stage < 2)), "stage %d: reason %u (%s) counted %u times", stage, y, kWhy[y], (u32)(s_why[y] - w0[y]));
        }
        CHECK(s_shape[0].ok && s_shape[1].ok, "the corners were not learnt");
        CHECK(s_seen_cpu > 5 && s_plain > 5 && !s_slots_used, "no ordinary draws");
        u32 on_cpu_now = 0; for (int k = 0; k < s_nfx; k++) for (u32 e = R32(s_fx[k].node + 0x60); e; e = R32(e + 0x120)) on_cpu_now += R32(e + 0xD0);
        CHECK(on_cpu_now > 5000, "only %u particles", on_cpu_now);
        for (int f = 0; f < 300 && (!s_slots_used || pc_fx_why(0)); f++) one_frame(24, 0);   /* (the refusal is over) */
        int frames = 1; u32 over;
        do { one_frame(24, 0); over = 0; for (int k = 0; k < s_nfx; k++) { const u32 e = R32(s_fx[k].node + 0x60); over += e && slot_of(e) >= 0; } } while (over < 30 && ++frames < 50);
        CHECK(over == 30 && frames < 20, "%u of 30 came over in %d frames", over, frames);
        pc_fx_stats_get(&st);
        CHECK(st.taken >= 30 && st.taken_particles > 5000 && !st.births_lost && !st.declined && !st.crowded, "%llu buffers, %llu particles, lost %llu, declined %llu, crowded %llu", (unsigned long long)st.taken,
              (unsigned long long)st.taken_particles, (unsigned long long)st.births_lost, (unsigned long long)st.declined, (unsigned long long)st.crowded);
        const u32 c1 = s_cpu_updates;
        for (int f = 0; f < 60; f++) one_frame(24, 0);
        CHECK(s_cpu_updates == c1, "%u more updates on the CPU", s_cpu_updates - c1);
        for (int k = 0; k < s_nfx; k++) s_fx[k].end = 0;
        for (int f = 0; f < 200; f++) one_frame(24, 0);
        CHECK(!s_slots_used && !s_em_live, "they did not end");
        printf("ok   first: 30 fires on the CPU with %u particles, every reason counted; over to the GPU within %d frames, none left behind\n", on_cpu_now, frames);
    }
    /* 1b. not one particle is lost, moved or born again on the way over: each against its own straight line */
    {
        pc_fx_gpu_set(0);
        const int k = add(def[0], 400, 100, 0, -1);
        for (int f = 0; f < 50; f++) one_frame(24, 0);
        const u32 e = R32(s_fx[k].node + 0x60), n0 = R32(e + 0xD0), from = R32(e + 0x12C);
        static struct { float x[3], v[3]; int32_t born, death; } was[512];
        for (u32 i = 0; i < n0; i++) {
            const u32 q = from + 32 * i, a = R32(q + 16), b = R32(q + 20);
            for (u32 x = 0; x < 3; x++) was[i].x[x] = RF(q + 4 * x);
            was[i].v[0] = h2f(a & 0xFFFF); was[i].v[1] = h2f(b >> 16); was[i].v[2] = h2f(b & 0xFFFF);
            was[i].born = (int32_t)R32(q + 12); was[i].death = was[i].born + (int32_t)(h2f(a >> 16) * 1440.0f + 0.5f);
        }
        const int32_t t0 = s_tick;
        pc_fx_gpu_set(1);
        one_frame(24, 0);
        const int s = slot_of(R32(s_fx[k].node + 0x60));
        CHECK(s >= 0 && n0 > 200, "not taken over (%u particles)", n0);
        for (int f = 0; f < 5 && s >= 0; f++) {
            if (f) one_frame(24, 0);
            const float t = (float)(s_tick - t0) / 1440.0f;
            u32 lost = 0, found = 0, over = 0; double worst = 0;
            for (u32 i = 0; i < n0; i++) {
                if (was[i].death <= s_tick) { over++; continue; }
                double best = 1e9;
                for (u32 p = 0; p < FXG_SLOT; p++) {
                    const part* q = &s_gpu[s].p[p];
                    if (!q->on || q->born != was[i].born || q->death != was[i].death || q->v[0] != was[i].v[0] || q->v[1] != was[i].v[1]) continue;
                    double d = 0; for (int x = 0; x < 3; x++) d = fmax(d, fabs(q->x[x] + pc_fx_origin(s)[x] - (was[i].x[x] + (double)was[i].v[x] * t)));
                    if (d < best) best = d;
                }
                if (best > 1e8) lost++; else { found++; if (best > worst) worst = best; }
            }
            CHECK(!lost && found + over == n0 && worst < 0.1, "frame %d: %u of %u lost, %u over, worst %g cm", f, lost, n0, over, worst);
            if (f == 4) printf("ok   on the way over: %u particles, %u of them over by the fifth frame, none lost, the worst %.3f cm off its line\n", n0, over, worst);
        }
        s_fx[k].end = 0;
        for (int f = 0; f < 200; f++) one_frame(24, 0);
    }

    /* 2. a steady one, at several frame rates: nothing lost, no gaps, its turns at 30 a second */
    for (int q = 0; q < 4; q++) {
        static const int32_t tk[4] = { 48, 24, 10, 6 };
        const u32 b0 = s_births, a0 = s_born_all, st0 = s_steps, c0 = s_cpu_updates;
        const int k = add(def[0], 120, 100, 0, -1);
        s_nwatch = 0; s_watch_slot = ~0u;
        const int frames = 6 * 1440 / tk[q];
        for (int f = 0; f < frames; f++) {
            one_frame(tk[q], f & 1);
            const u32 e = R32(s_fx[k].node + 0x60);   /* (the first turn of a fast frame may make none) */
            if (e && s_watch_slot == ~0u) { const int s = slot_of(e); CHECK(s >= 0, "no slot"); s_watch_slot = (u32)s; }
        }
        CHECK(s_watch_slot != ~0u, "never a slot");
        draw_thread(); one_frame(tk[q], 0);
        qsort(s_born_at, s_nwatch, 4, by_int);
        int32_t gap = 0; for (u32 i = 1; i < s_nwatch; i++) { const int32_t d = s_born_at[i] - s_born_at[i - 1]; if (d > gap) gap = d; }
        const u32 born = s_births - b0, all = s_born_all - a0;
        CHECK(all >= 700 && all <= 740, "%u births made", all);
        CHECK(born + 8 >= all && born <= all, "births %u of %u", born, all);
        CHECK(s_nwatch >= 690, "only %u births looked at", s_nwatch);      /* (else the gap says nothing) */
        CHECK(gap <= 30, "a gap of %d ticks", gap);
        const u32 turns = s_steps - st0;
        CHECK(turns >= 170 && turns <= 190, "%u turns in 6 s", turns);
        printf("ok   %3d fps: %u of %u births on the GPU, longest gap %d ticks (12 between two), %u turns in %d frames\n", 1440 / tk[q], born, all, gap, turns, frames);
        s_fx[k].end = 0;
        for (int f = 0; f < 4 * 1440 / tk[q]; f++) one_frame(tk[q], 0);
        CHECK(!s_fx[k].live && !s_slots_used && !s_em_live, "it did not end: live %d slots %u buffers %u", s_fx[k].live, s_slots_used, s_em_live);
        (void)c0;
    }

    /* 3. out of view, on parents of every tier */
    {
        for (int t = -1; t < 4; t++) for (int hid = 0; hid < 2; hid++) {
            if (t >= 0 && hid) continue;
            const u32 st0 = s_steps, pl0 = (u32)s_c.places;
            const int k = add(def[1], 60, 100, hid, t);
            s_blend_on = t & 1;
            s_local = t == 1;
            for (int f = 0; f < 240; f++) one_frame(24, 0);
            const u32 em = R32(s_fx[k].node + 0x60);
            CHECK(em && slot_of(em) >= 0, "not on the GPU");
            if (em && t >= 0) {                       /* in the parent's space: about its zero, or where the emitter is seen from the parent now */
                const float x = s_local ? 0.0f : (float)s_fx[k].at[0] - RF(R32(s_parent[t] + 0xF8) + 64 + 48);
                CHECK(RF(em) - 300 < x && RF(em + 12) + 300 > x && RF(em + 12) - RF(em) < 6000, "its box is not in its parent's space: %g %g, %g", RF(em), RF(em + 12), x);
            }
            if (em && t < 0) CHECK(RF(em) < s_fx[k].at[0] && RF(em + 12) > s_fx[k].at[0], "its box is not about it: %g %g, %g", RF(em), RF(em + 12), s_fx[k].at[0]);
            s_local = 0;
            s_steps -= st0;
            const u32 want = t == 0 ? 240 : hid ? 31 : t >= 2 ? 60 : 120, got = s_steps;     /* (in view on a parent that is not: it waits for it, two turns at most) */
            s_steps += st0;
            CHECK(got >= want - want / 8 && got <= want + want / 4 + 6, "tier %d hidden %d: %u turns, about %u wanted", t, hid, got, want);
            if (!t) CHECK(s_worlds > 400, "the game was asked for a matrix %u times", s_worlds);      /* its turn and its place, every frame */
            if (t >= 0) CHECK((u32)s_c.places - pl0 > 200, "its place followed %u times", (u32)s_c.places - pl0);
            printf("ok   %s tier %2d%s: %u turns in 240 frames\n", t < 0 ? "free,    " : "attached,", t, hid ? ", out of view" : "", got);
            s_fx[k].end = 0;
            for (int f = 0; f < 200; f++) one_frame(24, 0);
            CHECK(!s_fx[k].live && !s_slots_used, "it did not end");
        }
    }

    /* 4. a crowd of all kinds that come and go, pauses, wrong measurements */
    {
        s_poison = 1;
        const u32 h0 = (u32)s_c.held, s0 = (u32)s_c.stepped;
        for (int f = 0; f < 1500; f++) {
            for (int q = 0; q < 2; q++) if (f < 1200) add(def[ri(6)], rnd(20, 900), rnd(0.05f, 2.0f), !ri(3), (int)ri(5) - 1);
            one_frame(f % 300 > 280 ? 0 : (int32_t)(8 + ri(40)), (int)ri(2));
        }
        for (int f = 0; f < 200; f++) one_frame(24, 0);
        pc_fx_stats_get(&st);
        CHECK(!s_slots_used && !s_em_live, "left over: %u slots, %u buffers", s_slots_used, s_em_live);
        CHECK(st.bad_results > 0, "no wrong measurement was seen");
        printf("ok   crowd: %u packets, held %u, stepped %u, births %llu (lost %llu), kept back %llu, no slot %llu; draws whole %u, cut %u; wrong measurements %llu\n", s_packets,
               (u32)s_c.held - h0, (u32)s_c.stepped - s0, (unsigned long long)st.births, (unsigned long long)st.births_lost, (unsigned long long)st.kept_back,
               (unsigned long long)s_c.no_slot, s_whole_draws, s_split_draws, (unsigned long long)st.bad_results);
        s_poison = 0;
    }

    /* 5. definitions full of numbers that are none */
    {
        for (int f = 0; f < 900; f++) {
            if (f < 700 && s_spare < ARRAY - 0x40000u) {
                const u32 d = make_def(ri(6));
                static const u32 bad[8] = { 0x7FC00000u, 0xFFC00000u, 0x7F800000u, 0xFF800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x00000001u, 0x80000000u };
                for (u32 k = 0; k < 1u + ri(12); k++) {
                    const u32 o = 0x10u + 4u * ri((0x230u - 0x10u) / 4u);
                    if (o == 0x9C || o == 0xD0 || o == 0xEC || (o >= 0xFC && o < 0x100)) continue;      /* counts, addresses, kinds: the game's own */
                    P(d + o, bad[ri(8)]);
                }
                add(d, rnd(20, 400), rnd(0.05f, 1.0f), !ri(3), (int)ri(5) - 1);
            }
            one_frame(24, 0);
        }
        for (int k = 0; k < s_nfx; k++) s_fx[k].end = 0;
        for (int f = 0; f < 1500 && s_slots_used; f++) one_frame(48, 0);
        pc_fx_stats_get(&st);
        CHECK(!st.check_bad, "%llu bad values in packets", (unsigned long long)st.check_bad);
        printf("ok   extremes: %llu values put right, %llu emitters refused, %llu packets checked, %llu bad\n", (unsigned long long)st.cleaned, (unsigned long long)st.declined,
               (unsigned long long)st.checked, (unsigned long long)st.check_bad);
    }

    /* 6. the lists go off: new ones to the CPU, nothing crashes */
    {
        for (int k = 0; k < 20; k++) add(def[0], 100, 100, 0, -1);
        for (int f = 0; f < 30; f++) one_frame(24, 0);
        CHECK(s_slots_used >= 20, "%u slots", s_slots_used);
        s_lists = 0;
        const u32 c0 = s_cpu_updates;
        const int k = add(def[0], 100, 100, 0, -1);
        for (int f = 0; f < 30; f++) one_frame(24, 0);
        CHECK(s_cpu_updates > c0 && slot_of(R32(s_fx[k].node + 0x60)) < 0, "a new one went to the GPU without lists");
        CHECK(s_why[Y_LISTS] > 20, "not counted");
        printf("ok   lists off: a new emitter stays on the CPU\n");
        s_lists = 1;
        for (int f = 0; f < 10; f++) one_frame(24, 0);
        CHECK(slot_of(R32(s_fx[k].node + 0x60)) >= 0, "it did not come over when the lists were back");
        s_lists = 0;
    }
    {                                                 /* a frame's counts are taken when the next one begins */
        const uint64_t turns = s_c.stepped, held = s_c.held;
        pc_fx_stats_get(&st);
        const uint64_t born = st.births;
        one_frame(24, 0);
        CHECK(*s_st[1] == turns && *s_st[2] == held && *s_st[4] == born && born, "the rows of pc_stats: %llu turns of %llu, %llu held of %llu, %llu births of %llu", (unsigned long long)*s_st[1],
              (unsigned long long)turns, (unsigned long long)*s_st[2], (unsigned long long)held, (unsigned long long)*s_st[4], (unsigned long long)born);
    }
    s_ahead = 60000; for (int f = 0; f < 64; f++) one_frame(24, 0);      /* the log's lines, once */
    pc_fx_stats_get(&st);
    CHECK(!st.stale, "%llu draws of a packet that was over", (unsigned long long)st.stale);
    CHECK(!s_wrong_parts, "%u emitters whose parts were not 0 .. 17 in order", s_wrong_parts);
    CHECK(!st.check_bad, "the check found bad values");
    printf(s_bad ? "%d checks failed\n" : "all checks passed\n", s_bad);
    return s_bad ? 1 : 0;
}
