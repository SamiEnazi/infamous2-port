/* test_pc_blend.c -- drawn places (../pc_blend.c) on the host: no game, no GPU, runs in a second or two.
 *     python -I test_pc_blend_run.py
 * It lays out nodes, draw instances and joints in a block of "guest memory" as the game does, moves them at the world
 * clock's rates, draws at other rates through the real hooks, and looks at what a reader of instance + 0x1C and node + 0xF8
 * finds. The expected matrices are made here in double precision, apart from the code under test. After every frame the
 * game's own bytes must be what the game wrote. */
#include "../pc_blend.c"

static int s_pass, s_fail;
static const char* s_what = "";
#define OK(c, ...) do { if (c) s_pass++; else { s_fail++; if (s_fail < 40) { printf("[FAIL] %s, line %d: ", s_what, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static uint32_t s_rng = 20261222;
static uint32_t rnd(uint32_t n) { s_rng = s_rng * 1664525u + 1013904223u; return (s_rng >> 8) % n; }
static double frnd(double a, double b) { return a + (b - a) * rnd(1u << 20) / (double)(1u << 20); }

/* ---- guest memory, hooks, clock -------------------------------------------------------------------------------------- */
#define GUEST (192u << 20)
uint8_t* vm_base;
static uint32_t s_brk = 0xB00000;                       /* past what the code reads at fixed places */
static int s_no_memory;
static uint32_t galloc(uint32_t n) { const uint32_t ea = s_brk; s_brk += (n + 127u) & ~127u; if (s_brk > GUEST) { printf("test: guest memory full\n"); exit(2); } return ea; }
void* _sys_malloc(uint32_t n) { return s_no_memory ? NULL : (void*)(uintptr_t)galloc(n); }

static struct { uint32_t at; ppu_hook_fn fn; } s_hooks[32];
static int s_nhooks;
int ppu_hook_exists(uint32_t a) { (void)a; return 1; }
int ppu_hook_set(uint32_t a, ppu_hook_fn f) { for (int i = 0; i < s_nhooks; i++) if (s_hooks[i].at == a) { s_hooks[i].fn = f; return 1; } s_hooks[s_nhooks].at = a; s_hooks[s_nhooks++].fn = f; return 1; }
ppu_hook_fn ppu_hook_get(uint32_t a) { for (int i = 0; i < s_nhooks; i++) if (s_hooks[i].at == a) return s_hooks[i].fn; return NULL; }
void ppu_hook_call(ppu_context* c, ppu_hook_body b) { b(c); }
static int s_overlap, s_fences;
void inf2_rthread_fence(ppu_context* c) { (void)c; s_fences++; }
int inf2_rthread_overlap(void) { return s_overlap; }
unsigned long long ps3_ms_now(void) { return 0; }
static ppu_context s_ctx;
static void call(uint32_t at, ppu_hook_body body) { ppu_hook_get(at)(&s_ctx, body); }

typedef struct { uint32_t obj, serial; int tier; float alpha; } clk_t;
static clk_t s_clk[1 << 16];
static int s_wc_on = 1;
static clk_t* clk(uint32_t obj) { uint32_t h = (obj >> 4) * 2654435761u >> 16; while (s_clk[h].obj && s_clk[h].obj != obj) h = (h + 1) & 0xFFFF; return &s_clk[h]; }
int wc_on(void) { return s_wc_on; }
int wc_tier(uint32_t obj) { const clk_t* k = clk(obj); return k->obj ? k->tier : 0; }
static int s_compared;                                  /* objects compared with the clock: one wc_alpha each */
float wc_alpha(uint32_t obj) { s_compared++; const clk_t* k = clk(obj); return k->obj ? k->alpha : 1.0f; }
uint32_t wc_serial(uint32_t obj) { const clk_t* k = clk(obj); return k->obj ? k->serial : 0; }
static uint32_t s_keys[1 << 15], s_nkeys;               /* what the clock knows, each once */
static int s_names = 1;                                 /* 0 = the clock names nothing: only the culls are seen */
uint32_t wc_objects(uint32_t* keys, uint32_t cap, int held)
{
    uint32_t n = 0;
    for (uint32_t i = 0; s_names && s_wc_on && i < s_nkeys; i++) if (n < cap && !(held && clk(s_keys[i])->tier == WC_EVERY_FRAME)) keys[n++] = s_keys[i];
    return n;
}
void pc_skin_walk(void) {}

/* ---- double matrices, row vectors ------------------------------------------------------------------------------------- */
typedef struct { double m[4][4]; } D4;
static D4 d_id(void) { D4 r; memset(&r, 0, sizeof r); for (int i = 0; i < 4; i++) r.m[i][i] = 1; return r; }
static D4 d_mul(D4 a, D4 b) { D4 r; for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { r.m[i][j] = 0; for (int k = 0; k < 4; k++) r.m[i][j] += a.m[i][k] * b.m[k][j]; } return r; }
static D4 d_lerp(D4 a, D4 b, double t) { D4 r; for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) r.m[i][j] = a.m[i][j] + (b.m[i][j] - a.m[i][j]) * t; return r; }
static void axis_quat(const double ax[3], double ang, double q[4]) { const double l = sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]), s = sin(ang / 2) / l; q[0] = ax[0] * s; q[1] = ax[1] * s; q[2] = ax[2] * s; q[3] = cos(ang / 2); }
static D4 d_make(const double q[4], const double s[3], const double p[3])
{
    const double x = q[0], y = q[1], z = q[2], w = q[3];
    D4 r = {{{1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w), 0}, {2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w), 0},
             {2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y), 0}, {p[0], p[1], p[2], 1}}};
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) r.m[i][j] *= s[i];
    return r;
}
static D4 d_turn(double ax, double ay, double az, double ang, double px, double py, double pz)
{
    const double a[3] = {ax, ay, az}, s[3] = {1, 1, 1}, p[3] = {px, py, pz};
    double q[4];
    axis_quat(a, ang, q);
    return d_make(q, s, p);
}
static D4 d_inv(D4 a)                                   /* Gauss-Jordan */
{
    D4 r = d_id();
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int i = c + 1; i < 4; i++) if (fabs(a.m[i][c]) > fabs(a.m[p][c])) p = i;
        for (int j = 0; j < 4; j++) { double x = a.m[c][j]; a.m[c][j] = a.m[p][j]; a.m[p][j] = x; x = r.m[c][j]; r.m[c][j] = r.m[p][j]; r.m[p][j] = x; }
        const double k = 1 / a.m[c][c];
        for (int j = 0; j < 4; j++) { a.m[c][j] *= k; r.m[c][j] *= k; }
        for (int i = 0; i < 4; i++) if (i != c) { const double f = a.m[i][c]; for (int j = 0; j < 4; j++) { a.m[i][j] -= f * a.m[c][j]; r.m[i][j] -= f * r.m[c][j]; } }
    }
    return r;
}
static double d_far(D4 a, D4 b) { double e = 0; for (int i = 0; i < 3; i++) { const double d = a.m[3][i] - b.m[3][i]; e += d * d; } return sqrt(e); }
static double d_axes(D4 a, D4 b) { double e = 0; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) e = fmax(e, fabs(a.m[i][j] - b.m[i][j])); return e; }
static void WF(uint32_t ea, double v) { const float f = (float)v; uint32_t u; memcpy(&u, &f, 4); W32(ea, u); }
static double RD(uint32_t ea) { const uint32_t u = R32(ea); float f; memcpy(&f, &u, 4); return f; }
static void put(uint32_t ea, D4 m) { for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) WF(ea + 16u * i + 4u * j, m.m[i][j]); }
static D4 get(uint32_t ea) { D4 r; for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) r.m[i][j] = RD(ea + 16u * i + 4u * j); return r; }

/* ---- the game's objects ------------------------------------------------------------------------------------------------ */
typedef struct { uint32_t node, inst, pivot, matrices, n; } thing;
static uint32_t s_vt_plain, s_vt_other;
static thing thing_new(uint32_t n, int skinned)
{
    thing a;
    a.n = n;
    a.node = galloc(0x240); a.inst = galloc(0x100); a.pivot = galloc(0x120);
    a.matrices = n > 1 ? galloc(64u * n) : a.node + 0xB0u;
    memset(vm_base + a.node, 0, 0x240); memset(vm_base + a.inst, 0, 0x100); memset(vm_base + a.pivot, 0, 0x120);
    W32(a.node, s_vt_plain); W32(a.node + 0x14, a.pivot);
    W32(a.node + 0x60, 0xFFFFFFFFu);
    for (int i = 0; i < 4; i++) WF(a.node + 0x70 + 4u * i, 1);
    WF(a.node + 0x8C, 1);
    W32(a.node + 0xF8, a.matrices); W32(a.node + 0xFC, n);
    W32(a.node + 0x128, a.inst);
    W32(a.inst + 0x1C, a.matrices); W32(a.inst + 0x50, a.node); W32(a.inst + 4, skinned ? galloc(48u * n) : 0);
    W32(a.inst + 0x5C, 0xFFFF0000u);
    for (uint32_t i = 0; i < n; i++) put(a.matrices + 64u * i, d_id());
    put(a.node + 0xB0, d_id());
    return a;
}
static void world_to(const thing* a, D4 w)              /* the game's update of a free node */
{
    put(a->node + 0xB0, w);
    if (a->n > 1) put(a->matrices, w);
    W32(a->node + 0xF0, R32(a->node + 0xF0) + 1);
}
static void clock_new(uint32_t node, int tier) { clk_t* k = clk(node); if (!k->obj) s_keys[s_nkeys++] = node; k->obj = node; k->tier = tier; k->serial = 1; k->alpha = 0; }
static void updated(uint32_t node) { clk_t* k = clk(node); k->serial++; k->alpha = 0; }

/* attach a to p's joint with a local place (turn q, scale s, offset p) */
static void attach(const thing* a, uint32_t parent, int32_t joint, const double q[4], const double s[3], const double o[3])
{
    W32(a->node + 0x1C, parent); W32(a->node + 0x60, (uint32_t)joint); vm_base[a->node + 0x64] = 1;
    for (int i = 0; i < 4; i++) WF(a->node + 0x80 + 4u * i, q[i]);
    for (int i = 0; i < 3; i++) { WF(a->node + 0x70 + 4u * i, s[i]); WF(a->node + 0x90 + 4u * i, o[i]); }
}
/* .. and into the parent's list of what hangs on it (0x1BF848, 0x223400: at the end) */
static void hang(const thing* a, uint32_t parent)
{
    const uint32_t last = R32(parent + 0x114);
    W32(a->node + 0x20, 0); W32(a->node + 0x24, last);
    W32(last ? last + 0x20 : parent + 0x110, a->node);
    W32(parent + 0x114, a->node);
}
static D4 local_now(const thing* a)
{
    double q[4], s[3], o[3];
    for (int i = 0; i < 4; i++) q[i] = RD(a->node + 0x80 + 4u * i);
    for (int i = 0; i < 3; i++) { s[i] = RD(a->node + 0x70 + 4u * i); o[i] = RD(a->node + 0x90 + 4u * i); }
    return d_make(q, s, o);
}

/* ---- a drawn frame ------------------------------------------------------------------------------------------------------ */
#define MAXT 6000
static thing s_things[MAXT];
static int s_nthings;
static D4* s_seen[MAXT];                                /* what a reader found in the walk, [n] */
static uint32_t s_orig[MAXT];                           /* hash of the game's bytes before the frame */
static float s_dt;
static int s_touch = 1;
static uint32_t hash_things(int i)
{
    const thing* a = &s_things[i];
    uint32_t h = 2166136261u;
    for (uint32_t k = 0; k < 0x240; k++) h = (h ^ vm_base[a->node + k]) * 16777619u;
    if (a->n > 1) for (uint32_t k = 0; k < 64u * a->n; k++) h = (h ^ vm_base[a->matrices + k]) * 16777619u;
    return h;
}
static void nothing(ppu_context* c) { (void)c; }
static void (*s_in_walk)(void);                         /* the jobs' eyes, where a case has something for them */
static void walk_body(ppu_context* c)
{
    for (int i = 0; i < s_nthings; i++) {
        const thing* a = &s_things[i];
        if (!a->node) continue;
        if (s_touch) { c->gpr[3] = a->inst; call(0x00139460u, nothing); call(0x00183ABCu, nothing); }
    }
    for (int i = 0; i < s_nthings; i++) {
        const thing* a = &s_things[i];
        if (!a->node) continue;
        const uint32_t s = R32(a->inst + 0x1C), b = R32(a->node + 0xF8);
        OK(s == b || !(s_touch || s_names), "the instance and the node show different matrices (%08X %08X)", s, b);
        for (uint32_t k = 0; k < a->n; k++) s_seen[i][k] = get(s + 64u * k);
    }
    if (s_in_walk) s_in_walk();
}
static float s_slow = 1;                                /* seconds in one of the game's */
static void frame(float dt)
{
    s_dt = dt;
    uint32_t u; memcpy(&u, &dt, 4); W32(0x00A2C508u & (GUEST - 1u), u);
    const float real = dt * s_slow; memcpy(&u, &real, 4); W32(0x00A2C500u & (GUEST - 1u), u);
    for (int i = 0; i < s_nthings; i++) if (s_things[i].node) s_orig[i] = hash_things(i);
    s_ctx.thread_id = 1;
    s_ctx.gpr[1] = 0x10000 + 0xF000;
    call(0x002E7BECu, walk_body);
    for (int i = 0; i < s_nthings; i++) {
        if (!s_things[i].node) continue;
        OK(hash_things(i) == s_orig[i], "the walk changed the game's own bytes of thing %d", i);
        OK(R32(s_things[i].node + 0xF8) == s_things[i].matrices, "node + 0xF8 was not given back");
        const uint32_t s = R32(s_things[i].inst + 0x1C);
        OK(s == s_things[i].matrices || ours(s), "instance + 0x1C points nowhere");
        for (uint32_t k = 0; k < s_things[i].n && s != s_things[i].matrices; k++) { const D4 now = get(s + 64u * k); OK(!memcmp(&now, &s_seen[i][k], sizeof now), "the jobs after the walk read other matrices"); }
    }
}
static int track(thing a) { const int i = s_nthings++; s_things[i] = a; s_seen[i] = (D4*)calloc(a.n, sizeof(D4)); return i; }
static void clear(void)
{
    for (int i = 0; i < s_nthings; i++) free(s_seen[i]);
    s_nthings = 0;
    s_nkeys = 0;
    s_in_walk = NULL;
    for (int i = 0; i < 12; i++) frame(0.016f);
    memset(s_clk, 0, sizeof s_clk);
    s_touch = s_names = 1;
}
static int blended(int i) { return ours(R32(s_things[i].inst + 0x1C)); }

/* An object that is updated every 1/rate seconds on a path, drawn at fps; calls check after each drawn frame. */
typedef D4 (*path_fn)(double t);
static D4 p_line(double t) { return d_turn(0.2, 1, 0.1, 0.7, 100 + 600 * t, 50 - 200 * t, 10 + 90 * t); }
static D4 p_turn(double t) { return d_turn(0.3, 1, -0.4, 2.0 * t, 300 + 500 * t, 0, 200 * t); }

/* ---- a zone's flat list, as the game keeps it (0x2EC214, 0x2EC100, 0x6A3548) -------------------------------------------- */
#define NZONE 3
#define NLISTED 40
static struct { uint32_t list, cap; } s_zone[NZONE];
static uint32_t s_region[NZONE], s_reg[NLISTED];
static int s_first, s_in[NLISTED];                       /* the first listed thing; the zone it is in, -1 = none */
static uint64_t s_entries_blended;
static void entry_add(int z, uint32_t rec, uint32_t set)
{
    const uint32_t l = s_zone[z].list, n = R32(l + 0x60);
    if (n == s_zone[z].cap) {                            /* it grows: somewhere else, the old place is another's */
        const uint32_t cap = s_zone[z].cap ? 2 * s_zone[z].cap : 4, d = galloc(28 * cap), old = R32(l + 0x5C);
        memcpy(vm_base + d, vm_base + old, 28 * n);
        memset(vm_base + old, 0xEE, 28 * n);
        W32(l + 0x5C, d); s_zone[z].cap = cap;
    }
    const uint32_t e = R32(l + 0x5C) + 28 * n, node = R32(rec);
    W32(e, rec); W32(e + 4, R32(node + 0x128)); W32(e + 8, node + 0xB0); W32(e + 0xC, 0x1234); W32(e + 0x10, set); W32(e + 0x14, 0x77); W32(e + 0x18, 0x00100020);
    W32(l + 0x60, n + 1);
}
static int s_adding;
static void add_body(ppu_context* c) { (void)c; for (uint32_t s = 0; s < R32(s_reg[s_adding] + 0xC); s++) entry_add(s_in[s_adding], s_reg[s_adding], s); }
static void listed_in(int k, int z)
{
    const uint32_t node = s_things[s_first + k].node;
    W32(node + 0x18, s_region[z]); s_in[k] = z;
    s_adding = k;
    s_ctx.gpr[3] = s_zone[z].list; s_ctx.gpr[4] = s_reg[k]; s_ctx.thread_id = 1;
    call(0x002EC214u, add_body);
}
static void listed_out(int k)
{
    const uint32_t l = s_zone[s_in[k]].list, d = R32(l + 0x5C);
    for (uint32_t i = 0; i < R32(l + 0x60);)
        if (R32(d + 28 * i) == s_reg[k]) { const uint32_t n = R32(l + 0x60) - 1; memmove(vm_base + d + 28 * i, vm_base + d + 28 * n, 28); W32(l + 0x60, n); } else i++;
    s_in[k] = -1;
}
/* what the jobs find: each entry's matrix is the one its object is drawn with; everything else in it is the game's */
static void lists_seen(void)
{
    uint32_t found[NLISTED] = {0};
    for (int z = 0; z < NZONE; z++) {
        const uint32_t d = R32(s_zone[z].list + 0x5C), n = R32(s_zone[z].list + 0x60);
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t e = d + 28 * i, rec = R32(e), node = R32(rec), ea = R32(e + 8);
            int k = 0;
            while (k < NLISTED && s_reg[k] != rec) k++;
            if (k == NLISTED) { OK(ea == node + 0xB0, "an entry that is nobody's was changed"); continue; }
            const D4 m = get(ea), *drawn = &s_seen[s_first + k][0];
            found[k]++;
            OK(!memcmp(&m, drawn, sizeof m), "thing %d, frame %u: the jobs look for it %g cm from where it is drawn (axes %g, entry %08X, block %08X, own %08X)", k, S.frame, d_far(m, *drawn), d_axes(m, *drawn), ea, R32(R32(node + 0x128) + 0x1C), node + 0xB0);
            OK(ea == node + 0xB0 || (ours(ea) && blended(s_first + k)), "an entry points nowhere");
            OK(s_in[k] == z && R32(e + 4) == R32(node + 0x128) && R32(e + 0xC) == 0x1234 && R32(e + 0x10) < 8 && R32(e + 0x14) == 0x77 && R32(e + 0x18) == 0x00100020, "an entry was damaged");
            s_entries_blended += ea != node + 0xB0;
        }
    }
    for (int k = 0; k < NLISTED; k++) OK(found[k] == (s_in[k] < 0 ? 0 : R32(s_reg[k] + 0xC)), "thing %d has %u entries", k, found[k]);
}
static void lists(void)
{
    for (int z = 0; z < NZONE; z++) {
        const uint32_t e = galloc(0x40), a = galloc(0x40), o = galloc(0x100);
        memset(vm_base + e, 0, 0x40); memset(vm_base + a, 0, 0x40); memset(vm_base + o, 0, 0x100);
        s_zone[z].list = galloc(0x100); s_zone[z].cap = 0;
        memset(vm_base + s_zone[z].list, 0, 0x100);
        W32(s_zone[z].list + 0x5C, galloc(16));
        W32(e + 0x14, a); W32(a + 8, o); W32(o + 0x9C, s_zone[z].list);
        s_region[z] = e;
        if (z == 1) {                                    /* a room (kind 2) inside the zone: the list is the outer one's */
            const uint32_t in = galloc(0x40), ia = galloc(0x40), io = galloc(0x100);
            memset(vm_base + in, 0, 0x40); memset(vm_base + ia, 0, 0x40); memset(vm_base + io, 0, 0x100);
            W32(in + 0x14, ia); W32(ia + 8, io); vm_base[io + 0x4F] = 2; W32(io + 0x9C, 0xDEADBEEF); W32(in + 0x18, e);
            s_region[z] = in;
        }
    }
    s_first = s_nthings;
    s_entries_blended = 0;
    static double x[NLISTED], goes[NLISTED];
    for (int k = 0; k < NLISTED; k++) {
        const int i = track(thing_new(k % 5 == 0 ? 3 : 1, 0));
        s_reg[k] = galloc(16);
        W32(s_reg[k], s_things[i].node); W32(s_reg[k] + 0xC, 1 + rnd(4));
        W32(s_things[i].node + 0x1C8, s_reg[k]);
        s_in[k] = -1; x[k] = 0; goes[k] = 5;
        listed_in(k, (int)rnd(NZONE));
        clock_new(s_things[i].node, 1);
    }
    for (int z = 0; z < NZONE; z++) for (int k = 0; k < 5; k++) { const uint32_t other = galloc(16), node = galloc(0x200); memset(vm_base + node, 0, 0x200); W32(other, node); entry_add(z, other, 0); }
    s_touch = 0;
    s_in_walk = lists_seen;
    for (int f = 0; f < 3000; f++) {
        for (int k = 0; k < NLISTED; k++) {
            const thing* a = &s_things[s_first + k];
            if (rnd(60) == 0) goes[k] = rnd(2) ? 0 : frnd(1, 9);
            if (f % 2 == k % 2) {
                x[k] += 2 * goes[k];
                const D4 w = d_turn(0, 1, 0, 0.01 * x[k], x[k], 10, k);
                world_to(a, w);
                for (uint32_t j = 1; j < a->n; j++) put(a->matrices + 64 * j, w);
                updated(a->node);
            }
            clk(a->node)->alpha = f % 2 == k % 2 ? 0 : 0.5f;
            if (rnd(150) == 0) {                          /* taken off, somewhere else, back on: also inside one frame */
                const int z = (int)rnd(NZONE + 1);
                if (s_in[k] >= 0) listed_out(k);
                if (z < NZONE) listed_in(k, z);
            }
        }
        frame(1 / 60.0f);
    }
    OK(s_entries_blended > 20000, "only %llu entries were blended", (unsigned long long)s_entries_blended);
    /* a registration that is not its own; a list of nonsense; no zone */
    const thing* a = &s_things[s_first];
    if (s_in[0] < 0) listed_in(0, 0);
    for (int f = 0; f < 12; f++) {
        W32(a->node + 0x1C8, f < 3 ? s_reg[1] : f < 6 ? 0xFFFFFFFFu : f < 9 ? 7 : s_reg[0]);
        frame(1 / 60.0f);
    }
    W32(a->node + 0x18, 0);
    frame(1 / 60.0f); frame(1 / 60.0f);
    /* everything stands still, nothing on the clock: the lists are the game's to the last byte */
    s_names = 0;
    for (int f = 0; f < 3; f++) frame(1 / 60.0f);
    for (uint32_t f = 0; f < KEEP_FRAMES + 2; f++) frame(1 / 60.0f);
    int left = 0;
    for (int z = 0; z < NZONE; z++) for (uint32_t i = 0; i < R32(s_zone[z].list + 0x60); i++) { const uint32_t e = R32(s_zone[z].list + 0x5C) + 28 * i; left += R32(e + 8) != R32(R32(e)) + 0xB0; }
    OK(!left, "%d entries still point at a block", left);
    clear();
}

int main(void)
{
    vm_base = (uint8_t*)calloc(1, GUEST);
    if (!vm_base) return 2;
    /* two vtables: + 0x54 -> descriptor -> code */
    s_vt_plain = galloc(0x100); s_vt_other = galloc(0x100);
    { const uint32_t d = galloc(16), e = galloc(16); W32(d, PLAIN_LOCAL); W32(e, 0x00123456); W32(s_vt_plain + 0x54, d); W32(s_vt_other + 0x54, e);
      const uint32_t h = galloc(16); W32(h, HOLDER); W32(s_vt_plain + 0x98, h); W32(s_vt_other + 0x98, h);
      W32(SWAYING + 0x54, d); W32(SWAYING + 0x98, e); }
    pcb_install();
    OK(S.on, "not installed");

    s_what = "every frame, unattached: untouched";
    {
        const int i = track(thing_new(1, 0));
        clock_new(s_things[i].node, 0);
        for (int f = 0; f < 50; f++) { world_to(&s_things[i], p_turn(f / 60.0)); updated(s_things[i].node); frame(1 / 60.0f); OK(!blended(i), "blended"); }
        OK(s_live_n == 0, "in the table (%u)", s_live_n);
        const int j = track(thing_new(1, 0));               /* the clock does not know it */
        for (int f = 0; f < 5; f++) { world_to(&s_things[j], p_turn(f / 60.0)); frame(1 / 60.0f); OK(!blended(j), "blended"); }
        OK(s_live_n == 0, "in the table (%u)", s_live_n);
        clear();
    }

    s_what = "steady motion at every tier and screen rate";
    {
        const double rate[4] = {0, 30, 15, 7.5}, fps[] = {37, 60, 97, 144, 240};
        for (int tier = 1; tier < 4; tier++)
            for (int r = 0; r < 5; r++)
                for (int p = 0; p < 2; p++) {
                    path_fn path = p ? p_turn : p_line;
                    if (fps[r] < rate[tier]) continue;
                    const int i = track(thing_new(1, 0));
                    clock_new(s_things[i].node, tier);
                    world_to(&s_things[i], path(0));
                    const double T = 1 / rate[tier];
                    double last = 0, worst = 0, worst_axes = 0;
                    int n = 0;
                    for (int f = 0; f < 400; f++) {
                        const double now = f / fps[r];
                        if (now >= last + T - 1e-9) { last += T; world_to(&s_things[i], path(last)); updated(s_things[i].node); n++; }
                        clk(s_things[i].node)->alpha = (float)((now - last) / T);
                        frame((float)(1 / fps[r]));
                        if (n < 2) continue;
                        const D4 want = path(now - T), got = s_seen[i][0];
                        worst = fmax(worst, d_far(want, got)); worst_axes = fmax(worst_axes, d_axes(want, got));
                    }
                    OK(worst < 0.02, "tier %d, %g fps, path %d: %g cm off", tier, fps[r], p, worst);
                    OK(worst_axes < 0.002, "tier %d, %g fps, path %d: axes %g off", tier, fps[r], p, worst_axes);
                    clear();
                }
        OK(S.st.teleports == 0 && S.st.eased == 0, "steady motion: %llu teleports, %llu eased", (unsigned long long)S.st.teleports, (unsigned long long)S.st.eased);
    }

    s_what = "slow motion: as smooth as at full speed";
    {
        const double fps[] = {60, 90, 144, 300};
        const unsigned long long eased = S.st.eased;
        s_slow = 5;
        for (int r = 0; r < 4; r++) {
            const int i = track(thing_new(1, 0));
            clock_new(s_things[i].node, 1);
            world_to(&s_things[i], p_line(0));
            const double T = 1 / 30.0;                      /* the updates come in real time, the world goes a fifth as fast */
            double last = 0, worst = 0;
            int n = 0;
            for (int f = 0; f < 400; f++) {
                const double now = f / fps[r];
                if (now >= last + T - 1e-9) { last += T; world_to(&s_things[i], p_line(last / 5)); updated(s_things[i].node); n++; }
                clk(s_things[i].node)->alpha = (float)((now - last) / T);
                frame((float)(1 / fps[r] / 5));
                if (n < 2) continue;
                worst = fmax(worst, d_far(p_line((now - T) / 5), s_seen[i][0]));
            }
            OK(worst < 0.02, "%g fps: %g cm off", fps[r], worst);
            clear();
        }
        s_slow = 1;
        OK(S.st.eased == eased, "%llu eased", (unsigned long long)S.st.eased - eased);
    }

    s_what = "standing still: the game's own bytes";
    {
        const int i = track(thing_new(1, 0));
        clock_new(s_things[i].node, 2);
        world_to(&s_things[i], p_turn(1));
        for (int f = 0; f < 30; f++) { if (f % 4 == 0) updated(s_things[i].node); clk(s_things[i].node)->alpha = (f % 4) / 4.0f; frame(1 / 60.0f); OK(!blended(i), "blended at frame %d", f); }
        clear();
    }

    s_what = "spawn and teleport: nothing in between";
    {
        const int i = track(thing_new(1, 0));
        clock_new(s_things[i].node, 1);
        double x = 0;
        for (int f = 0; f < 200; f++) {
            if (f % 2 == 0) { x += f == 100 ? 4000 : 20; world_to(&s_things[i], d_turn(0, 1, 0, 0, x, 0, 0)); updated(s_things[i].node); }
            clk(s_things[i].node)->alpha = (f % 2) / 2.0f;
            frame(1 / 60.0f);
            const double at = s_seen[i][0].m[3][0], want = f < 2 ? x : f == 100 || f == 101 ? x : x - 20 + 10 * (f % 2);
            OK(fabs(at - want) < 0.01, "frame %d: at %g, not %g", f, at, want);
        }
        OK(S.st.teleports == 1, "%llu teleports", (unsigned long long)S.st.teleports);
        /* the address is used again by something else, somewhere else */
        W32(s_things[i].node, s_vt_other);
        world_to(&s_things[i], d_turn(0, 1, 0, 0, x + 30, 0, 0)); updated(s_things[i].node);
        clk(s_things[i].node)->alpha = 0;
        frame(1 / 60.0f);
        OK(fabs(s_seen[i][0].m[3][0] - (x + 30)) < 1e-3, "a new object at an old address is blended from the old one");
        clear();
    }

    s_what = "tier changes and early updates: no jump";
    {
        for (int run = 0; run < 40; run++) {
            const int i = track(thing_new(1, 0));
            int tier = 1 + (int)rnd(3);
            clock_new(s_things[i].node, tier);
            const double rate[4] = {60, 30, 15, 7.5}, fps = 60 + rnd(100), speed = 600;
            double last = 0, x0 = 0, worst = 0, seen = 0;
            D4 before = d_id();
            int changes = 0;
            for (int f = 0; f < 600; f++) {
                const double now = f / fps;
                int go = 0;
                if (rnd(40) == 0) { const int nt = (int)rnd(4); changes += nt != tier; if (nt < tier) go = rnd(2); tier = nt; clk(s_things[i].node)->tier = tier; }
                const double T = tier ? 1 / rate[tier] : 1 / fps;
                if (go || !tier || now - last >= T - 1e-9) { last = now; world_to(&s_things[i], d_turn(0, 1, 0, now * 0.5, speed * now, 0, 0)); updated(s_things[i].node); }
                clk(s_things[i].node)->alpha = tier ? (float)fmin(1, (now - last) / T) : 1.0f;
                frame((float)(1 / fps));
                const D4 at = s_seen[i][0];
                if (f > 30) worst = fmax(worst, d_far(at, before));
                before = at; seen = fmax(seen, fabs(at.m[3][0] - speed * now)); (void)x0;
            }
            /* a step of the picture is speed / fps; an offset easing out adds up to (tier's lag) x (its first frame's share) */
            const double step = speed / fps, most = step * 1.2 + speed * (2 / 7.5) * (1 - 1 / (1 + 20 / fps + 200 / (fps * fps)));
            OK(worst < most, "run %d (%g fps, %d changes): a step of %g cm, %g is usual, %g the most", run, fps, changes, worst, step, most);
            OK(seen < speed * 0.40, "run %d: %g cm behind", run, seen);
            clear();
        }
    }

    s_what = "attached: parent and child at their own rates";
    {
        const double rate[4] = {0, 30, 15, 7.5}, fps = 120, one[3] = {1, 1, 1};
        for (int pt = 0; pt < 4; pt++)
            for (int ct = 0; ct < 5; ct++) {               /* ct 4: the clock does not know the child */
                const thing car = thing_new(5, 0);
                const int c = track(thing_new(1, 0)), p = track(car);         /* the child is looked at first */
                clock_new(car.node, pt);
                if (ct < 4) clock_new(s_things[c].node, ct);
                const D4 joint = d_turn(0, 0, 1, 0.4, 30, 80, -20);
                const double yaxis[3] = {0.1, 1, 0.2};
                double lp = -1, lc = -1, worst = 0, worst_axes = 0, turned = 0;
                double q[4], off[3] = {12, 3, 4};
                for (int f = 0; f < 300; f++) {
                    const double now = f / fps;
                    const double Tp = pt ? 1 / rate[pt] : 1 / fps, Tc = ct && ct < 4 ? 1 / rate[ct] : ct == 4 ? Tp : 1 / fps;
                    if (now >= lp + Tp - 1e-9) {
                        lp = lp < 0 ? 0 : lp + Tp;
                        const D4 w = d_turn(0.1, 1, 0, 1.5 * lp, 900 * lp, 10, 300 * lp);
                        world_to(&car, w);
                        for (uint32_t k = 1; k < car.n; k++) put(car.matrices + 64u * k, d_mul(joint, w));
                        updated(car.node);
                    }
                    if (now >= lc + Tc - 1e-9) {
                        lc = lc < 0 ? 0 : lc + Tc;
                        axis_quat(yaxis, 0.9 * lc, q); off[0] = 12 + 30 * lc;
                        attach(&s_things[c], car.node, 2, q, one, off);
                        world_to(&s_things[c], d_mul(local_now(&s_things[c]), get(car.matrices + 192)));
                        if (ct < 4) updated(s_things[c].node);
                    }
                    clk(car.node)->alpha = pt ? (float)((now - lp) / Tp) : 1.0f;
                    if (ct < 4) clk(s_things[c].node)->alpha = ct ? (float)((now - lc) / Tc) : 1.0f;
                    frame((float)(1 / fps));
                    if (f < 60) continue;
                    /* in the hand: what the child shows relative to the joint the parent shows */
                    const D4 rel = d_mul(s_seen[c][0], d_inv(s_seen[p][3]));
                    const double tc = ct && ct < 4 ? now - Tc : ct == 4 && pt ? now - Tp : lc;
                    axis_quat(yaxis, 0.9 * tc, q);
                    const double o2[3] = {12 + 30 * tc, 3, 4};
                    const D4 want = d_make(q, one, o2);
                    worst = fmax(worst, d_far(rel, want)); worst_axes = fmax(worst_axes, d_axes(rel, want));
                    turned = fmax(turned, d_axes(rel, d_id()));
                }
                OK(worst < 0.05 && worst_axes < 0.003 && turned > 0.2, "parent tier %d, child tier %d: %g cm, axes %g off in the parent's hand", pt, ct, worst, worst_axes);
                clear();
            }
    }

    s_what = "skinned: joints and palette are one, also what is held";
    {
        for (int asked = 0; asked < 2; asked++) {
            const uint32_t n = 24;
            const thing man = thing_new(n, 1);
            const int m = track(man), h = track(thing_new(1, 0));
            const double one[3] = {1, 1, 1}, off[3] = {2, 9, 1}, q0[4] = {0, 0, 0, 1};
            D4 bind[24], pal[2][24];
            for (uint32_t k = 0; k < n; k++) bind[k] = d_turn(frnd(-1, 1), 1, frnd(-1, 1), frnd(0, 3), frnd(-40, 40), frnd(-90, 90), frnd(-20, 20));
            memset(pal, 0, sizeof pal);
            attach(&s_things[h], man.node, 7, q0, one, off);
            clock_new(man.node, 2);
            double last = -1, worst = 0, held = 0, step = 0;
            D4 before = d_id();
            int ups = 0, tier = 2;
            for (int f = 0; f < 400; f++) {
                const double fps = 90, now = f / fps, T = tier == 2 ? 1 / 15.0 : 1 / fps;
                if (f == 203) { tier = 0; clk(man.node)->tier = 0; }                     /* it is hit: every frame */
                if (last < 0 || tier == 0 || now >= last + T - 1e-9) {
                    last = last < 0 ? 0 : tier ? last + T : now;
                    memcpy(pal[0], pal[1], sizeof pal[0]);
                    const D4 w = d_turn(0, 1, 0, 1.2 * last, 400 * last, 0, 150 * last);
                    world_to(&man, w);
                    for (uint32_t k = 1; k < n; k++) put(man.matrices + 64u * k, d_mul(d_turn(1, k * 0.1, 0, sin(4 * last + k), 3.0 * k, 5, 1), w));
                    for (uint32_t k = 1; k < n; k++) pal[1][k] = d_mul(bind[k], get(man.matrices + 64u * k));
                    world_to(&s_things[h], d_mul(local_now(&s_things[h]), get(man.matrices + 64u * 8)));
                    updated(man.node); ups++;
                }
                float t = tier ? (float)((now - last) / T) : 1.0f, move[3] = {0, 0, 0};
                clk(man.node)->alpha = t;
                /* (the palettes ask at the character's first draw, after its cull: here after the walk's last frame is known) */
                frame((float)(1 / fps));
                if (asked) {
                    pcb_skin_t sk;
                    if (pcb_skin(man.node, &sk)) { t = sk.t; memcpy(move, sk.move, 12); }
                }
                if (ups < 2) continue;
                for (uint32_t k = 1; k < n; k++) {
                    D4 body = d_lerp(pal[0][k], pal[1][k], t), drawn = d_mul(bind[k], s_seen[m][k]);
                    for (int x = 0; x < 3; x++) body.m[3][x] += move[x];
                    worst = fmax(worst, fmax(d_far(body, drawn), 10 * d_axes(body, drawn)));
                }
                const D4 want = d_mul(local_now(&s_things[h]), s_seen[m][8]);
                held = fmax(held, d_far(want, s_seen[h][0]));
                if (f > 100) step = fmax(step, d_far(before, s_seen[m][0]));
                before = s_seen[m][0];
            }
            OK(worst < 0.02, "asked %d: the body is %g cm from its joints", asked, worst);
            OK(held < 0.02, "asked %d: the held thing is %g cm from the hand", asked, held);
            if (asked) OK(step < 14, "the change to every frame made a step of %g cm (4.7 a frame, 28 behind)", step);
            else OK(step > 20, "without pcb_skin the step should still be there (%g)", step);
            clear();
        }
    }

    s_what = "moving parts: turned on the drawn root, not squashed";
    {
        const thing car = thing_new(3, 0);
        const int i = track(car);
        clock_new(car.node, 2);
        double last = 0, worst = 0, thin = 0;
        int ups = 0;
        for (int f = 0; f < 300; f++) {
            const double now = f / 100.0, T = 1 / 15.0;
            if (f == 0 || now >= last + T - 1e-9) {
                if (f) last += T;
                const D4 w = d_turn(0, 1, 0, last, 500 * last, 0, 0);
                world_to(&car, w);
                put(car.matrices + 64, d_mul(d_turn(1, 0, 0, 12 * last, 80, -20, 100), w));   /* a wheel: 46 degrees an update */
                put(car.matrices + 128, d_mul(d_turn(1, 0, 0, 0, 80, -20, -100), w));
                updated(car.node); ups++;
            }
            clk(car.node)->alpha = (float)((now - last) / T);
            frame(0.01f);
            if (ups < 2) continue;
            const D4 rel = d_mul(s_seen[i][1], d_inv(s_seen[i][0])), fixed = d_mul(s_seen[i][2], d_inv(s_seen[i][0]));
            worst = fmax(worst, fmax(d_far(rel, d_turn(1, 0, 0, 0, 80, -20, 100)), d_far(fixed, d_turn(1, 0, 0, 0, 80, -20, -100))));
            for (int a = 0; a < 3; a++) { double l = 0; for (int k = 0; k < 3; k++) l += rel.m[a][k] * rel.m[a][k]; thin = fmax(thin, fabs(l - 1)); }
        }
        OK(worst < 0.03, "a wheel is %g cm off its axle", worst);
        OK(thin < 0.001, "a wheel is squashed by %g", thin);
        clear();
    }

    s_what = "mirrored, sheared, flat";
    {
        const D4 kinds[3] = {{{{-1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}}, {{{1, 0.5, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}}, {{{1, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}}};
        for (int k = 0; k < 3; k++)
            for (int joints_n = 1; joints_n < 4; joints_n += 2) {
                const thing a = thing_new((uint32_t)joints_n, 0);
                const int i = track(a);
                clock_new(a.node, 1);
                D4 w0 = d_id(), w1 = d_id();
                for (int f = 0; f < 60; f++) {
                    if (f % 3 == 0) { w0 = w1; w1 = d_mul(kinds[k], d_turn(0, 1, 0, f * 0.02, f * 5, 0, 0)); world_to(&a, w1); for (int j = 1; j < joints_n; j++) put(a.matrices + 64u * j, d_mul(d_turn(0, 0, 1, 0, 10, 0, 0), w1)); updated(a.node); }
                    clk(a.node)->alpha = (f % 3) / 3.0f;
                    frame(1 / 90.0f);
                    if (f < 6) continue;
                    const D4 want = d_lerp(w0, w1, (f % 3) / 3.0);
                    if (k == 2 && joints_n > 1) continue;      /* flat with joints: no inverse, the game's own (checked below) */
                    OK(d_far(want, s_seen[i][0]) < 0.01 && d_axes(want, s_seen[i][0]) < 1e-3, "kind %d, %d joints: %g cm, %g", k, joints_n, d_far(want, s_seen[i][0]), d_axes(want, s_seen[i][0]));
                }
                if (k == 2 && joints_n > 1) OK(!blended(i), "a flat model with joints was blended");
                clear();
            }
    }

    s_what = "pause and slow motion";
    {
        const int i = track(thing_new(1, 0));
        const uint32_t node = s_things[i].node;
        clock_new(node, 2);
        double game = 0, last = 0, shown = 0, worst = 0;
        world_to(&s_things[i], p_line(0));
        int ups = 0;
        for (int f = 0; f < 900; f++) {
            const double rate = f < 200 ? 1 : f < 300 ? 0 : f < 600 ? 0.1 : f < 650 ? 0 : 1, dt = rate / 120;
            game += dt;
            if (game >= last + 1 / 15.0 - 1e-9) { last += 1 / 15.0; world_to(&s_things[i], p_line(last)); updated(node); ups++; }
            clk(node)->alpha = (float)((game - last) * 15);
            if (f == 250) clk(node)->tier = 1;               /* a tier change while the game stands */
            if (f == 251) clk(node)->tier = 2;
            frame((float)dt);
            const double at = s_seen[i][0].m[3][0];
            if (ups > 1 && f != 0) worst = fmax(worst, fabs(at - shown) - 600 * dt);
            if (rate == 0 && f > 201 && f != 300) OK(fabs(at - shown) < 1e-3, "frame %d: moved %g cm in a pause", f, at - shown);
            shown = at;
        }
        OK(worst < 0.05, "a step %g cm longer than the game's time", worst);
        clear();
    }

    s_what = "absurd numbers";
    {
        const float nan = NAN, inf = INFINITY, bad_dt[] = {nan, -1, 0, 1e30f, inf, -inf}, bad_a[] = {nan, -1, 7, inf, -inf, 0.5f};
        const int i = track(thing_new(1, 0)), k = i + 2;
        track(thing_new(6, 1)); track(thing_new(4, 0));
        for (int x = i; x <= k; x++) clock_new(s_things[x].node, 1);
        for (int f = 0; f < 400; f++) {
            for (int x = i; x <= k; x++) {
                if (f % 3 == 0) {
                    world_to(&s_things[x], d_turn(0, 1, 0, f * 0.05, f * 4, 0, 0));
                    for (uint32_t b = 1; b < s_things[x].n; b++) put(s_things[x].matrices + 64u * b, d_turn(0, 1, 0, f * 0.05, f * 4 + 10, b, 0));
                    if (f % 21 == 0) WF(s_things[x].matrices + 4u * rnd(16u * s_things[x].n), f & 1 ? nan : inf);
                    updated(s_things[x].node);
                }
                clk(s_things[x].node)->alpha = bad_a[rnd(6)];
                if (rnd(5) == 0) clk(s_things[x].node)->tier = f < 390 ? (int)rnd(4) : 1;
            }
            frame(bad_dt[rnd(6)]);
            for (int x = i; x <= k; x++)
                for (uint32_t b = 0; b < s_things[x].n; b++) {
                    const uint32_t live = s_things[x].matrices + 64u * b;
                    int src = 1, out = 1;
                    for (int e = 0; e < 16; e++) { src &= isfinite(RD(live + 4u * e)) != 0; out &= isfinite(s_seen[x][b].m[e / 4][e % 4]) != 0; }
                    OK(out || !src, "thing %d matrix %u: not finite, though the game's is", x, b);
                }
        }
        /* and then the numbers are good again: so is the picture */
        for (int x = i; x <= k; x++) clk(s_things[x].node)->tier = 1;
        double worst = 0;
        for (int f = 0; f < 90; f++) {
            for (int x = i; x <= k; x++) {
                if (f % 3 == 0) {
                    world_to(&s_things[x], d_turn(0, 1, 0, 0, 2000 + f * 4, 0, 0));
                    for (uint32_t b = 1; b < s_things[x].n; b++) put(s_things[x].matrices + 64u * b, d_turn(0, 1, 0, 0, 2010 + f * 4, b, 0));
                    updated(s_things[x].node);
                }
                clk(s_things[x].node)->alpha = (f % 3) / 3.0f;
            }
            frame(1 / 90.0f);
            if (f > 45) for (int x = i; x <= k; x++) worst = fmax(worst, fabs(s_seen[x][s_things[x].n - 1].m[3][0] - (s_things[x].n > 1 ? 10 : 0) - (2000 + (f - 3) * 4)));
        }
        OK(worst < 0.05, "%g cm off after the numbers were good again", worst);
        clear();
    }

    s_what = "one bad time step while an offset eases out";
    for (int bad = 0; bad < 3; bad++) {
        const int i = track(thing_new(1, 0));
        const uint32_t node = s_things[i].node;
        clock_new(node, 2);
        double at = 0;
        for (int f = 0; f < 120; f++) {
            const int T = f < 62 ? 8 : 4, k = f < 62 ? f % 8 : (f - 62) % 4;
            if (f == 62) clk(node)->tier = 1;                 /* early: an offset */
            if (k == 0) { world_to(&s_things[i], d_turn(0, 1, 0, 0, 5.0 * f, 0, 0)); updated(node); }
            clk(node)->alpha = k / (float)T;
            frame(f == 63 ? (bad == 0 ? NAN : bad == 1 ? INFINITY : -1.0f) : 1 / 120.0f);
            at = s_seen[i][0].m[3][0];
            if (f == 62) OK(find(node)->easing, "no offset to test with");
        }
        OK(fabs(at - 5.0 * (119 - 4)) < 0.05, "kind %d: %g cm off half a second later", bad, at - 5.0 * (119 - 4));
        clear();
    }

    s_what = "moved between two updates";
    {
        const int i = track(thing_new(1, 0));
        const uint32_t node = s_things[i].node;
        clock_new(node, 2);
        double worst = 0, shown = 0;
        for (int f = 0; f < 200; f++) {                    /* a result that lands one frame after the update */
            if (f % 8 == 0) updated(node);
            if (f % 8 == 1) world_to(&s_things[i], d_turn(0, 1, 0, 0, 40.0 * (f / 8), 0, 0));
            clk(node)->alpha = (f % 8) / 8.0f;
            frame(1 / 120.0f);
            if (f > 24) worst = fmax(worst, fabs(s_seen[i][0].m[3][0] - shown));
            shown = s_seen[i][0].m[3][0];
        }
        OK(worst < 12, "a late result: a step of %g cm (5 a frame)", worst);
        worst = 0;
        for (int f = 0; f < 200; f++) {                    /* corrected late in the interval, by 30 cm */
            if (f % 8 == 0) { world_to(&s_things[i], d_turn(0, 1, 0, 0, 5000 + 40.0 * (f / 8), 0, 0)); updated(node); }
            if (f == 125) world_to(&s_things[i], d_turn(0, 1, 0, 0, 5000 + 40.0 * (f / 8) + 30, 0, 0));
            clk(node)->alpha = (f % 8) / 8.0f;
            frame(1 / 120.0f);
            if (f > 24) worst = fmax(worst, fabs(s_seen[i][0].m[3][0] - shown));
            shown = s_seen[i][0].m[3][0];
        }
        OK(worst < 14, "a correction: a step of %g cm (5 a frame)", worst);
        double off = 0;
        for (int f = 0; f < 200; f++) {                    /* something else moves it every frame */
            if (f % 8 == 0) updated(node);
            world_to(&s_things[i], d_turn(0, 1, 0, 0, 1000 + 5.0 * f, 0, 0));
            clk(node)->alpha = (f % 8) / 8.0f;
            frame(1 / 120.0f);
            if (f > 20 && f < 30) off = fmax(off, fabs(s_seen[i][0].m[3][0] - (1000 + 5.0 * f)));
        }
        OK(off < 6, "moved by something else every frame: %g cm behind", off);
        clear();
    }

    s_what = "drawn by the jobs only: the clock names it";
    {
        const int i = track(thing_new(1, 0));
        const uint32_t node = s_things[i].node;
        clock_new(node, 1);
        s_touch = 0;
        int n = 0;
        for (int f = 0; f < 60; f++) {
            if (f % 2 == 0) { world_to(&s_things[i], d_turn(0, 1, 0, 0, 10.0 * f, 0, 0)); updated(node); }
            clk(node)->alpha = (f % 2) / 2.0f;
            frame(1 / 60.0f);
            n += blended(i);
            if (f > 4) OK(fabs(s_seen[i][0].m[3][0] - (10.0 * (f - f % 2) - 20 + 10 * (f % 2))) < 0.01, "frame %d: at %g", f, s_seen[i][0].m[3][0]);
        }
        OK(n > 50, "blended in %d of 60 frames", n);
        clear();
    }

    s_what = "the ones that sway";
    {
        const int i = track(thing_new(1, 0));
        const thing a = s_things[i];
        W32(a.node, SWAYING); W32(a.node + 0x1A0, a.inst); W32(a.node + 0x128, 0x3F800000);
        clock_new(a.node, 1);
        s_touch = 0;
        int n = 0;
        for (int f = 0; f < 40; f++) {
            if (f % 2 == 0) { world_to(&a, d_turn(1, 0, 0, 0.01 * f, 500, 0, 0)); updated(a.node); }
            clk(a.node)->alpha = (f % 2) / 2.0f;
            frame(1 / 60.0f);
            n += blended(i);
            if (f > 4) OK(fabs(asin(s_seen[i][0].m[1][2]) - 0.01 * (f - 2)) < 1e-4, "frame %d: turned by %g", f, asin(s_seen[i][0].m[1][2]));
        }
        OK(n > 30, "blended in %d of 40 frames", n);
        clear();
    }

    s_what = "what hangs on a held object";
    {
        /* a body of three joints with a clock; a thing on its joint 1, one on that, one on its root that is let go, and one with
         * a clock of its own. No cull sees any of them */
        const int body = track(thing_new(3, 0)), held = track(thing_new(1, 0)), tip = track(thing_new(1, 0)), loose = track(thing_new(1, 0)), own = track(thing_new(1, 0));
        const double q[4] = {0, 0, 0, 1}, one[3] = {1, 1, 1}, o1[3] = {3, 0, 0}, o2[3] = {0, 5, 0}, o3[3] = {0, 0, 7};
        const thing* const T = s_things;
        attach(&T[held], T[body].node, 1, q, one, o1); hang(&T[held], T[body].node);
        attach(&T[tip], T[held].node, -1, q, one, o2); hang(&T[tip], T[held].node);
        attach(&T[loose], T[body].node, -1, q, one, o3); hang(&T[loose], T[body].node); vm_base[T[loose].node + 0x64] = 0;
        attach(&T[own], T[body].node, -1, q, one, o3); hang(&T[own], T[body].node);
        clock_new(T[body].node, 1);
        clock_new(T[own].node, 1);
        s_touch = 0;
        double last = 0, step = 0, least = 1e9;
        for (int f = 0; f < 90; f++) {
            if (f % 3 == 0) {
                const D4 w = d_turn(0, 1, 0, 0.02 * f, 6.0 * f, 0, 0);
                world_to(&T[body], w); put(T[body].matrices + 64, w); put(T[body].matrices + 128, d_mul(d_turn(1, 0, 0, 0.03 * f, 10, 20, 0), w));
                updated(T[body].node); updated(T[own].node);
                world_to(&T[held], d_mul(local_now(&T[held]), get(T[body].matrices + 128)));
                world_to(&T[tip], d_mul(local_now(&T[tip]), get(T[held].node + 0xB0)));
                world_to(&T[own], d_mul(local_now(&T[own]), w));
            }
            clk(T[body].node)->alpha = clk(T[own].node)->alpha = (f % 3) / 3.0f;
            const uint64_t was[3] = {s_q[Q_HELD], s_q[Q_HUNG], s_q[Q_BARE]};
            s_compared = 0;
            frame(1 / 90.0f);
            OK(s_q[Q_HELD] - was[0] == 2 && s_q[Q_HUNG] - was[1] == 2 && s_q[Q_BARE] == was[2], "frame %d: %d named, %d hung", f, (int)(s_q[Q_HELD] - was[0]), (int)(s_q[Q_HUNG] - was[1]));
            OK(s_compared == 4, "frame %d: compared %d times", f, s_compared);
            if (f < 8) continue;
            OK(d_far(s_seen[held][0], d_mul(local_now(&T[held]), s_seen[body][2])) < 1e-2, "frame %d: not in the hand: %g cm", f, d_far(s_seen[held][0], d_mul(local_now(&T[held]), s_seen[body][2])));
            OK(d_far(s_seen[tip][0], d_mul(local_now(&T[tip]), s_seen[held][0])) < 1e-2, "frame %d: not on what is in the hand", f);
            OK(d_far(s_seen[own][0], d_mul(local_now(&T[own]), s_seen[body][0])) < 1e-2, "frame %d: the one with a clock is off", f);
            OK(!blended(loose), "not attached, and blended");
            const double x = s_seen[tip][0].m[3][0];
            if (f > 8) { step = fmax(step, x - last); least = fmin(least, x - last); }
            last = x;
        }
        OK(step < 7.5 && least > 4.5, "the tip steps %g .. %g cm a frame, 6 is even", least, step);
        /* the same with the culls: still each once */
        s_touch = 1; s_compared = 0;
        frame(1 / 90.0f);
        OK(s_compared == 4, "with the culls: compared %d times", s_compared);
        /* somebody else's child, a ring, a list that leads nowhere */
        s_touch = 0;
        W32(T[held].node + 0x1C, T[own].node);
        uint64_t hung = s_q[Q_HUNG];
        frame(1 / 90.0f);
        OK(s_q[Q_HUNG] == hung, "a node whose parent is another one was followed");
        W32(T[held].node + 0x1C, T[body].node); W32(T[held].node + 0x20, T[held].node);
        W32(T[tip].node + 0x20, T[tip].node);             /* each its own next one: 256 x 256 */
        s_touch = 0;
        s_named = 0;
        frame(1 / 90.0f);
        OK(s_named > 256 && s_named < PCB_CAP + 9 * 256, "a ring: %u steps", s_named);
        W32(T[held].node + 0x110, 0); W32(T[held].node + 0x20, 0xFFFFFFF0u);
        frame(1 / 90.0f);
        W32(T[held].node + 0x20, 0); W32(T[tip].node + 0x20, 0);
        clear();
    }

    s_what = "updated every frame from now on, and nobody names it";
    {
        const int a = track(thing_new(1, 0)), b = track(thing_new(1, 0));
        const double q[4] = {0, 0, 0, 1}, one[3] = {1, 1, 1}, off[3] = {0, 30, 0};
        const uint32_t node = s_things[a].node;
        attach(&s_things[b], node, -1, q, one, off); hang(&s_things[b], node);
        clock_new(node, 1);
        s_touch = 0;
        const double dt = 1 / 144.0;
        double t = 0, left = 0, worst = 0;
        int end = 0;
        for (int f = 0; f < 200; f++, t += dt) {
            const int every = f >= 77;
            clk(node)->tier = every ? WC_EVERY_FRAME : 1;
            const double due = every ? t : floor(t * 30) / 30;
            const D4 w = d_turn(0, 1, 0, 0, 900 * due, 0, 0);
            if (every || floor(t * 30) != floor((t - dt) * 30)) { world_to(&s_things[a], w); world_to(&s_things[b], d_mul(local_now(&s_things[b]), w)); updated(node); }
            clk(node)->alpha = every ? 1.0f : (float)(t * 30 - floor(t * 30));
            frame((float)dt);
            const double behind = w.m[3][0] - s_seen[a][0].m[3][0];
            if (f > 20) OK(fabs(s_seen[b][0].m[3][0] - s_seen[a][0].m[3][0]) < 1e-2, "frame %d: what hangs on it is %g cm off", f, s_seen[b][0].m[3][0] - s_seen[a][0].m[3][0]);
            if (f == 77) OK(behind > 20, "nothing to ease: %g cm", behind);
            if (f > 77) { worst = fmax(worst, left - behind); OK(left - behind <= 0.16 * left + 0.06, "frame %d: %g cm behind, then %g", f, left, behind); }
            if (every && fabs(behind) < 1e-4 && !end) end = f;
            left = behind;
        }
        OK(end > 77 + 2 * (int)KEEP_FRAMES && end < 77 + 100, "done at frame %d (a step of %g cm at most)", end, worst);
        OK(!find(node) && !find(s_things[b].node), "still in the table");
        const uint32_t child = s_things[b].node;
        /* it is destroyed while its offset is on its way out: let go of at once */
        for (int f = 0; f < 40; f++) {
            clk(node)->tier = f < 20 ? 1 : WC_EVERY_FRAME;
            if (f % 4 == 0 || f >= 20) { world_to(&s_things[a], d_turn(0, 1, 0, 0, 10.0 * f, 0, 0)); updated(node); }
            clk(node)->alpha = (f % 4) / 4.0f;
            if (f == 22) {
                OK(blended(a), "nothing on its way out");
                s_ctx.gpr[3] = s_things[a].inst; call(0x00138288u, nothing);
                s_ctx.gpr[3] = s_things[b].inst; call(0x00138288u, nothing);
                s_things[a].node = s_things[b].node = 0;
            }
            frame((float)dt);
        }
        OK(!find(node) && !find(child), "kept although it is gone");
        clear();
    }

    s_what = "the records of what moves (job 210)";
    {
        /* a person: a skin, its copy of joint 1 in four records, refreshed by the game at every update (0x2EC588) */
        const int i = track(thing_new(4, 1));
        const thing a = s_things[i];
        static const uint32_t at[4] = {0x7C, 0x80, 0x84, 0x8C};
        uint32_t r[4];
        clock_new(a.node, 1);
        W32(a.inst + 0x5C, 0x00010000u);                    /* joint 1: matrix 2 */
        vm_base[a.inst + 0x58] = 2; vm_base[a.inst + 0x59] = 1;
        for (int k = 0; k < 4; k++) { r[k] = galloc(72); memset(vm_base + r[k], 0x5A, 72); W32(a.inst + at[k], r[k]); }
        s_touch = 0;
        for (int f = 0; f < 40; f++) {
            if (f % 2 == 0 && f < 30) {
                const D4 w = d_turn(0, 1, 0, 0.01 * f, 10.0 * f, 0, 0);
                world_to(&a, w);
                for (uint32_t k = 1; k < 4; k++) put(a.matrices + 64 * k, d_mul(d_turn(0, 0, 1, 0.1 * k, 0, 20.0 * k, 0), w));
                for (int k = 0; k < 4; k++) for (int y = 0; y < 4; y++) memcpy(vm_base + r[k] + 0x10 + 12 * y, vm_base + a.matrices + 128 + 16 * y, 12);
                updated(a.node);
            }
            clk(a.node)->alpha = f < 32 ? (f % 2) / 2.0f + 0.1f : 1.0f;
            frame(1 / 60.0f);
            if (f < 4) continue;
            const D4 game = get(a.matrices + 128), *want = f < 32 ? &s_seen[i][2] : &game;
            for (int k = 0; k < 4; k++) {
                int same = 1, rest = 1;
                for (int y = 0; y < 4; y++) for (int x = 0; x < 3; x++) same &= RD(r[k] + 0x10u + 12u * y + 4u * x) == want->m[y][x];
                for (int z = 0; z < 72; z++) if (z < 0x10 || z >= 0x40) rest &= vm_base[r[k] + z] == 0x5A;
                OK(same, "frame %d: record %d is not where the person is drawn", f, k);
                OK(rest, "frame %d: record %d: more was written than the place", f, k);
            }
            OK(f >= 32 || d_far(s_seen[i][2], game) > 1, "frame %d: not blended", f);
        }
        /* hidden (0x3244AC takes it off the records), seen again in the middle of an interval: no work, then no jump */
        double last = 0;
        for (int f = 40; f < 120; f++) {
            const int hidden = f >= 60 && f < 81;
            if (f % 4 == 0) { const D4 w = d_turn(0, 1, 0, 0, 5.0 * f, 0, 0); for (uint32_t k = 0; k < 4; k++) put(a.matrices + 64 * k, w); put(a.node + 0xB0, w); updated(a.node); }
            clk(a.node)->alpha = (f % 4) / 4.0f;
            vm_base[a.inst + 0x59] = !hidden;
            s_compared = 0;
            frame(1 / 120.0f);
            OK(!hidden || f < 60 + (int)KEEP_FRAMES + 1 || s_compared == 0, "frame %d: hidden, and followed", f);
            OK(hidden || f < 60 || f == 81 || s_seen[i][0].m[3][0] >= last - 1e-3, "frame %d: back from %g to %g", f, last, s_seen[i][0].m[3][0]);
            OK(hidden || f == 81 || f < 50 || s_seen[i][0].m[3][0] - last < 5.01, "frame %d: from %g to %g", f, last, s_seen[i][0].m[3][0]);
            last = s_seen[i][0].m[3][0];
        }
        clear();
    }

    s_what = "the zones' flat lists (jobs 208, 209)";
    lists();

    s_what = "destroyed instance: nobody writes to it";
    {
        const int i = track(thing_new(1, 0));
        const thing a = s_things[i];
        clock_new(a.node, 1);
        for (int f = 0; f < 21; f++) { if (f % 2 == 0) { world_to(&a, d_turn(0, 1, 0, 0, 10.0 * f, 0, 0)); updated(a.node); } clk(a.node)->alpha = (f % 2) / 2.0f + 0.25f; frame(1 / 60.0f); }
        OK(blended(i), "not blended");
        s_ctx.gpr[3] = a.inst;
        call(0x00138288u, nothing);
        s_things[i].node = 0;
        const uint32_t kept = R32(a.inst + 0x1C);
        OK(kept == a.matrices, "a freed instance points at our block");
        for (int f = 0; f < 5; f++) { world_to(&a, d_turn(0, 1, 0, 0, 200.0 + f, 0, 0)); updated(a.node); clk(a.node)->alpha = 0.5f; frame(1 / 60.0f); OK(R32(a.inst + 0x1C) == kept, "freed memory was written"); OK(s_inst_flips == 0, "a freed instance is pointed at a block"); }
        memset(vm_base + a.inst, 0xA5, 0x100);             /* somebody else's now */
        for (int f = 0; f < 20; f++) { world_to(&a, d_turn(0, 1, 0, 0, 200.0 + f, 0, 0)); updated(a.node); clk(a.node)->alpha = 0.5f; frame(1 / 60.0f); }
        int same = 1;
        for (int k = 0; k < 0x100; k++) same &= vm_base[a.inst + k] == 0xA5;
        OK(same, "freed memory was written");
        clear();
    }

    s_what = "the game's readers get the game's matrices";
    {
        const int i = track(thing_new(3, 0));
        const thing a = s_things[i];
        clock_new(a.node, 1);
        for (int f = 0; f < 21; f++) {
            if (f % 2 == 0) { const D4 w = d_turn(0, 1, 0, 0, 10.0 * f, 0, 0); world_to(&a, w); put(a.matrices + 64, w); put(a.matrices + 128, w); updated(a.node); }
            clk(a.node)->alpha = (f % 2) / 2.0f + 0.25f;
            frame(1 / 60.0f);
        }
        OK(blended(i), "not blended");
        extern void see_box(ppu_context*), see_angle(ppu_context*);
        s_ctx.gpr[1] = 0x1F000; s_ctx.gpr[3] = 0x1234; s_ctx.gpr[4] = a.inst; s_ctx.gpr[5] = 9;
        W32(0x100, a.matrices); W32(0x104, a.node);
        call(0x0066BDDCu, see_box);
        OK(s_ctx.gpr[1] == 0x1F000, "the stack pointer was not given back");
        s_ctx.gpr[3] = a.inst; s_ctx.gpr[4] = 9;
        call(0x0046AC58u, see_angle);
        OK(s_ctx.gpr[1] == 0x1F000, "the stack pointer was not given back");
        clear();
    }

    s_what = "helper nodes asked in the walk";
    {
        const thing a = thing_new(1, 0);                    /* no instance, its matrix is made on demand: + 0xF8 empty */
        W32(a.node + 0xF8, 0); W32(a.node + 0xFC, 0); W32(a.node + 0x128, 0);
        WF(a.pivot + 0x70, 3); WF(a.pivot + 0x74, 4); WF(a.pivot + 0x80, 3); WF(a.pivot + 0x84, 4);
        clock_new(a.node, 1);
        const uint32_t out = galloc(64);
        double worst = 0;
        for (int f = 0; f < 60; f++) {
            if (f % 2 == 0) { WF(a.node + 0x90, 20.0 * (f / 2)); updated(a.node); }
            clk(a.node)->alpha = (f % 2) / 2.0f;
            extern void ask(ppu_context*);
            s_ctx.thread_id = 1; s_ctx.gpr[4] = a.node; s_ctx.gpr[3] = out;
            uint32_t u; const float dt = 1 / 60.0f; memcpy(&u, &dt, 4); W32(0x00A2C508u, u);
            call(0x002E7BECu, ask);
            if (f < 4) continue;
            const double want = 20.0 * (f / 2) - 20 + 10 * (f % 2);
            worst = fmax(worst, fabs(RD(out + 48) - want));
            float v[4]; _mm_storeu_ps(v, ldv(&s_ctx.vr[2]));
            worst = fmax(worst, fabs(v[0] - (want + 3)));
            worst = fmax(worst, fabs(v[1] - 4));
            OK(v[3] == 77.0f, "v2's fourth word changed (%g)", v[3]);
        }
        OK(worst < 0.01, "%g cm off", worst);
        clear();
    }

    s_what = "the attached decals' own rows";
    {
        const int i = track(thing_new(2, 0));
        const thing a = s_things[i];
        const uint32_t d = galloc(0x80);
        clock_new(a.node, 1);
        W32(a.inst + 0x80, d); W32(a.inst + 0x5C, 0x00000000u);      /* joint 0: matrix 1 */
        for (int f = 0; f < 30; f++) {
            if (f % 2 == 0) { const D4 w = d_turn(0, 1, 0, f * 0.02, 10.0 * f, 0, 0); world_to(&a, w); put(a.matrices + 64, w); updated(a.node); }
            clk(a.node)->alpha = f < 28 ? (f % 2) / 2.0f + 0.1f : 1.0f;
            frame(1 / 60.0f);
            if (f < 4) continue;
            int same = 1;
            for (int r = 0; r < 4; r++) for (int k = 0; k < 3; k++) same &= RD(d + 0x10 + 12u * r + 4u * k) == s_seen[i][1].m[r][k];
            OK(same, "frame %d: the decal is not where its part is", f);
        }
        clear();
    }

    s_what = "the clock off, no memory";
    {
        const int i = track(thing_new(1, 0));
        clock_new(s_things[i].node, 1);
        for (int f = 0; f < 60; f++) {
            s_wc_on = f < 20 || f >= 40;
            if (f % 2 == 0) { world_to(&s_things[i], d_turn(0, 1, 0, 0, 10.0 * f, 0, 0)); updated(s_things[i].node); }
            clk(s_things[i].node)->alpha = (f % 2) / 2.0f + 0.25f;
            frame(1 / 60.0f);
            if (!s_wc_on) OK(!blended(i), "blended without a clock");
            if (f == 59) OK(blended(i), "not blended after the clock came back");
        }
        s_no_memory = 1;
        clear();
        for (int k = 0; k < 1200; k++) { const int x = track(thing_new(70, 0)); clock_new(s_things[x].node, 1); }
        for (int f = 0; f < 6; f++) {
            for (int k = 0; k < s_nthings; k++) { world_to(&s_things[k], d_turn(0, 1, 0, 0, 10.0 * f, 0, 0)); updated(s_things[k].node); clk(s_things[k].node)->alpha = 0.5f; }
            frame(1 / 60.0f);
        }
        OK(S.st.lost > 0, "1,200 x 70 matrices fitted where they cannot");
        s_no_memory = 0; S.full = 0;
        clear();
    }

    s_what = "everything at once";
    {
        enum { N = 700 };
        static int par[N], hung[N], ran[N];
        static double phase[N], last[N];
        static int tier[N];
        const double rate[4] = {0, 30, 15, 7.5}, one[3] = {1, 1, 1};
        double now = 0;
        memset(&S.st, 0, sizeof S.st);
        for (int i = 0; i < N; i++) {
            const uint32_t n = rnd(4) == 0 ? 2 + rnd(40) : 1;
            track(thing_new(n, n > 1 && rnd(2)));
            par[i] = i && rnd(3) == 0 ? (int)rnd((uint32_t)i) : -1;
            phase[i] = frnd(0, 6); last[i] = -9; tier[i] = (int)rnd(4);
            hung[i] = par[i] >= 0 && n == 1 && rnd(2);       /* no clock of its own: its parent moves it along */
            if (par[i] >= 0 && (hung[i] || rnd(2))) hang(&s_things[i], s_things[par[i]].node);
            if (!hung[i]) clock_new(s_things[i].node, tier[i]);
            else {
                const double q[4] = {0, 0, 0, 1}, off[3] = {frnd(-30, 30), 5, 0};
                attach(&s_things[i], s_things[par[i]].node, s_things[par[i]].n > 2 ? 1 : -1, q, one, off);
            }
        }
        double worst = 0, off_hand = 0;
        uint64_t together = 0;
        for (int f = 0; f < 700; f++) {
            const double dt = rnd(50) ? frnd(0.004, 0.03) : rnd(2) ? 0 : 0.3;
            now += dt;
            for (int i = 0; i < N; i++) {
                const thing* a = &s_things[i];
                ran[i] = 0;
                if (hung[i]) {                               /* (its parent comes before it) */
                    const thing* p = &s_things[par[i]];
                    if ((ran[i] = ran[par[i]])) world_to(a, d_mul(local_now(a), get(p->matrices + (p->n > 2 ? 128u : 0u))));
                    continue;
                }
                if (rnd(300) == 0) { tier[i] = (int)rnd(4); clk(a->node)->tier = tier[i]; }
                const double T = tier[i] ? 1 / rate[tier[i]] : 0;
                if (now - last[i] >= T || rnd(100) == 0) {
                    last[i] = now; ran[i] = 1;
                    if (rnd(1500) == 0) phase[i] += 100;     /* a teleport */
                    double q[4], ax[3] = {0.2, 1, 0.1 * (i % 7)}, off[3] = {300 * sin(now + phase[i]), 20 * cos(now), phase[i]};
                    axis_quat(ax, now + phase[i], q);
                    if (par[i] >= 0 && !(a->n > 1 && R32(a->inst + 4))) {
                        const thing* p = &s_things[par[i]];
                        attach(a, p->node, p->n > 2 ? 1 : -1, q, one, off);
                        world_to(a, d_mul(local_now(a), get(p->matrices + (p->n > 2 ? 128u : 0u))));
                    } else world_to(a, d_make(q, one, off));
                    const D4 w = get(a->matrices);
                    for (uint32_t k = 1; k < a->n; k++) put(a->matrices + 64u * k, d_mul(d_turn(1, 0, 0, sin(now * 3 + k), k, 2, 0), w));
                    updated(a->node);
                }
                clk(a->node)->alpha = tier[i] ? (float)fmin(1, (now - last[i]) / T) : 1.0f;
            }
            s_touch = rnd(20) != 0;
            frame((float)dt);
            for (int i = 0; i < N; i++) {
                const thing* a = &s_things[i];
                if (hung[i]) {
                    const thing* p = &s_things[par[i]];
                    off_hand = fmax(off_hand, d_far(s_seen[i][0], d_mul(local_now(a), s_seen[par[i]][p->n > 2 ? 2 : 0])));
                    together += blended(i);
                }
                for (uint32_t k = 0; k < a->n; k++) for (int e = 0; e < 16; e++) if (!isfinite(s_seen[i][k].m[e / 4][e % 4])) { OK(0, "not finite"); e = 16; }
                if (par[i] < 0) worst = fmax(worst, fabs(s_seen[i][0].m[3][0]));
            }
        }
        OK(off_hand < 0.05 && together > 5000, "what hangs on something was drawn %g cm from it (%llu blended)", off_hand, (unsigned long long)together);
        OK(worst < 1000, "a free object was drawn %g cm out", worst);
        OK(S.st.lost == 0, "%llu lost", (unsigned long long)S.st.lost);
        OK(S.st.moved > 50000 && S.st.attached > 10000 && S.st.eased > 100, "too little happened: %llu %llu %llu", (unsigned long long)S.st.moved, (unsigned long long)S.st.attached, (unsigned long long)S.st.eased);
        clear();
        for (uint32_t f = 0; f < DROP_FRAMES + 2; f++) frame(0.016f);
        OK(s_live_n == 0, "%u objects never left the table", s_live_n);
        uint32_t left = 0;
        for (uint32_t h = 0; h < PCB_HASH; h++) left += s_hash[h] != 0;
        OK(left == 0, "%u entries left in the hash", left);
    }

    s_what = "the overlapped submission is waited for";
    { s_overlap = 1; const int n = s_fences; frame(0.016f); OK(s_fences == n + 1, "%d fences", s_fences - n); s_overlap = 0; }

    printf("%s: %d checks, %d failed\n", s_fail ? "FAILED" : "OK", s_pass + s_fail, s_fail);
    return s_fail != 0;
}
void see_box(ppu_context* c)
{
    const uint32_t inst = (uint32_t)c->gpr[4];
    OK(R32(inst + 0x1C) == R32(0x100) && R32(inst + 0x50) == R32(0x104), "0x66BDDC sees %08X", R32(inst + 0x1C));
    OK(c->gpr[3] == 0x1234 && c->gpr[5] == 9, "its other arguments changed");
}
void see_angle(ppu_context* c) { const uint32_t inst = (uint32_t)c->gpr[3]; OK(R32(inst + 0x1C) == R32(0x100) && c->gpr[4] == 9, "0x46AC58 sees %08X", R32(inst + 0x1C)); }
static void own_world(ppu_context* c) { M4 m; if (local_of((uint32_t)c->gpr[4], &m)) stm(vm_base + (uint32_t)c->gpr[3], &m); }
static void own_place(ppu_context* c) { stv(&c->vr[2], _mm_set1_ps(77.0f)); }
void ask(ppu_context* c)
{
    const uint64_t out = c->gpr[3], node = c->gpr[4];
    ppu_hook_get(0x004AB55Cu)(c, own_world);
    c->gpr[3] = node;
    ppu_hook_get(0x004AAF28u)(c, own_place);
    c->gpr[3] = out;
}
