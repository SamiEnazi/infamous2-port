/* inf2_pose_rate.c without the game: the file itself, a small guest memory, stand-ins for the four functions of the game it calls,
 * for the function it stands in front of and for the clock. Exit 0 = everything below holds. */
#include "libs/game/inf2_pose_rate.c"
#include <math.h>

uint8_t* vm_base;
static int t_due, t_tier, t_blend = 1, t_layers = 1, t_half, t_missing;
static int n_body, n_walk, n_none, n_carry, n_bad;
static ppu_hook_fn t_slot;
static const uint32_t A = 0x100000, M = 0x200000, BONES = 0x300000, RIG = 0x400000, BODY = 0x410000, PAL0 = 0x500000, PAL1 = 0x510000, REND = 0x520000, BLOCK = 0x530000;
enum { N = 60 };

int ps3_host_small_cpu(void) { return 0; }
unsigned long long ps3_ms_now(void) { static unsigned long long t; return t += 7; }
int inf2_dlogic_half_on(void) { return t_half; }
int pc_skin_blending(void) { return t_blend; }
int wc_on(void) { return 1; }
int wc_peek(uint32_t o) { return o == M ? t_due : 1; }
int wc_tier(uint32_t o) { (void)o; return t_tier; }
int ppu_hook_exists(uint32_t a) { return a == 0x32C04u; }
int ppu_hook_set(uint32_t a, ppu_hook_fn f) { (void)a; t_slot = f; return 1; }
void ppu_hook_call(ppu_context* c, ppu_hook_body b) { b(c); }

#define CHECK(x) do { if (!(x)) { n_bad++; fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)
static void put_f(uint32_t ea, float f) { uint32_t u; memcpy(&u, &f, 4); W32(ea, u); }
static float get_f(uint32_t ea) { uint32_t u = R32(ea); float f; memcpy(&f, &u, 4); return f; }
static float rnd(float a, float b) { static uint32_t s = 12345; s = s * 1664525u + 1013904223u; return a + (b - a) * (float)(s >> 8) / 16777216.0f; }
static void turn_mat(float m[4][4], float ax, float ay, float scale, const float p[3])
{
    const float cx = cosf(ax), sx = sinf(ax), cy = cosf(ay), sy = sinf(ay);
    const float r[3][3] = { { cy, sx * sy, -cx * sy }, { 0, cx, sx }, { sy, -sx * cy, cx * cy } };
    for (int i = 0; i < 3; i++) { for (int k = 0; k < 3; k++) m[i][k] = r[i][k] * scale; m[i][3] = 0; m[3][i] = p[i]; }
    m[3][3] = 1;
}
static void put_m(uint32_t ea, float m[4][4]) { for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) put_f(ea + 16u * i + 4u * k, m[i][k]); }
static void mul(const float a[4][4], const float b[4][4], float o[4][4])
{
    for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) { double v = 0; for (int j = 0; j < 4; j++) v += (double)a[i][j] * (double)b[j][k]; o[i][k] = (float)v; }
}
static float s_local[N][4][4], s_root[4][4];
static void set_root(float ax, float ay, float x, float z) { const float p[3] = { x, 500, z }; turn_mat(s_root, ax, ay, 1.1f, p); put_m(M + 0xB0, s_root); W32(M + 0xF0, R32(M + 0xF0) + 1); }
/* the function behind the hook: a pose as the game leaves it, its job done at once but still marked as out */
static void body_32C04(ppu_context* c)
{
    CHECK((uint32_t)c->gpr[3] == A);
    n_body++;
    if (!t_layers) { W8(A + 0x610, 0xFF); return; }
    const uint32_t s = 1u - R8(M + 0x11E), r = M + 0x1F0 + 96 * s;
    W8(M + 0x11E, (uint8_t)s);
    memcpy(vm_base + r, vm_base + M + 0xB0, 64); memcpy(vm_base + BONES, vm_base + M + 0xB0, 64);
    W32(r + 0x40, R32(M + 0xF0)); W32(r + 0x44, R32(NOW_AT)); W32(M + 0x1D4, R32(M + 0xF0));
    for (uint32_t b = 1; b < N; b++) { float w[4][4]; mul(s_local[b], s_root, w); put_m(BONES + 64 * b, w); }
    W8(A + 0x610, 3); W8(A + 0x66C, 1);
}
static void next_hook(ppu_context* c, ppu_hook_body b) { b(c); }
ppu_hook_fn ppu_hook_get(uint32_t a) { (void)a; return next_hook; }
static void g_block(ppu_context* c) { CHECK((uint32_t)c->gpr[3] == 0x530100u); c->gpr[3] = BLOCK; }
static void g_walk(ppu_context* c) { CHECK((uint32_t)c->gpr[3] == A && (uint32_t)c->gpr[4] == BLOCK); n_walk++; c->gpr[3] = (uint64_t)t_layers; c->lr = 1; }
static void g_none(ppu_context* c) { CHECK((uint32_t)c->gpr[3] == A); n_none++; W8(A + 0x610, 0xFF); }
static void g_carry(ppu_context* c)
{
    CHECK((uint32_t)c->gpr[3] == M && c->gpr[4] == 0);
    n_carry++;
    const uint32_t s = 1u - R8(M + 0x11E), r = M + 0x1F0 + 96 * s;
    W8(M + 0x11E, (uint8_t)s);
    memcpy(vm_base + r, vm_base + M + 0xB0, 64);
    W32(r + 0x40, R32(M + 0xF0)); W32(r + 0x44, R32(NOW_AT));
}
void* ps3_module_ppu_fn(uint32_t a)
{
    return t_missing ? NULL : a == 0xF35E0 ? (void*)g_block : a == 0x30158 ? (void*)g_walk : a == 0x2D220 ? (void*)g_none : a == 0x32BF14 ? (void*)g_carry : NULL;
}
/* one frame of the character; 1 = its pose was computed */
static int frame(uint32_t ticks)
{
    static ppu_context c;
    const int before = n_body;
    W32(NOW_AT, R32(NOW_AT) + ticks);
    c.thread_id = 1; c.gpr[3] = A; c.gpr[1] = 0x600000; c.lr = 0x32F8C;
    t_slot(&c, body_32C04);
    CHECK(c.lr == 0x32F8C);
    if (n_body == before) { CHECK(R8(A + 0x610) == 0xFF); CHECK(R8(A + 0x66C) == 0); }
    W8(A + 0x66C, 0);
    return n_body != before;
}
static double worst(void)
{
    double e = 0;
    for (uint32_t b = 1; b < N; b++) { float w[4][4]; mul(s_local[b], s_root, w); for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) { const double d = fabs((double)get_f(BONES + 64 * b + 16u * i + 4u * k) - (double)w[i][k]); if (!(d <= e)) e = d; } }
    return e;
}
int main(void)
{
    vm_base = calloc(1, 0x1000000);
    W32(JOBS_AT, 0x530100); W32(NOW_AT, 0xFFFFFF00u);                 /* (the clock runs over during the test) */
    W32(A + 0x618, M); W32(A + 0x614, REND + 0x100); W32(REND + 0x114, RIG); W32(M + 0x14, BODY); W32(M + 0x128, REND);
    W32(M + 0xF8, BONES); W32(M + 0xFC, N); W32(M + 0x1F0 + 0x48, PAL0); W32(M + 0x250 + 0x48, PAL1);
    for (int b = 0; b < N; b++) { const float p[3] = { rnd(-90, 90), rnd(-90, 90), rnd(-90, 90) }; turn_mat(s_local[b], rnd(-3, 3), rnd(-3, 3), 1.0f, p); }
    set_root(0.3f, 1.0f, 41000, -83000);
    inf2_pose_rate_install();
    CHECK(t_slot != NULL);
    if (!t_slot) return 1;

    t_due = 0; t_tier = WC_FAR;
    CHECK(frame(24) == 1);                                            /* no pose yet */
    /* its root stands still: three frames held, nothing written but the token */
    static uint8_t was[0x600000];
    W8(A + 0x610, 0xFF);
    memcpy(was, vm_base, sizeof was);
    for (int i = 0; i < 3; i++) CHECK(frame(24) == 0);
    CHECK(n_walk == 0 && n_carry == 0);
    CHECK(memcmp(was + A, vm_base + A, 0x1000) == 0 && memcmp(was + M, vm_base + M, 0x1000) == 0 && memcmp(was + BONES, vm_base + BONES, 64 * N) == 0);
    W32(M + 0xF0, 77); CHECK(frame(24) == 0 && R32(M + 0x1D4) == 77 && n_carry == 0);   /* a new stamp, the same root */
    t_due = 1; CHECK(frame(24) == 1); t_due = 0;
    /* it is carried along: bones and palette go with it, still held */
    for (int i = 1; i <= 9; i++) { set_root(0.3f + 0.1f * (float)i, 1.0f - 0.2f * (float)i, 41000.0f + 40.0f * (float)i, -83000.0f + 25.0f * (float)i); CHECK(frame(24) == 0); }
    CHECK(n_carry == 9);
    const double e = worst();
    CHECK(e < 0.1);
    CHECK(memcmp(vm_base + BONES, vm_base + M + 0xB0, 64) == 0);
    /* what makes it run out of turn */
    t_due = 1; frame(24); t_due = 0;
    CHECK(frame(359) == 0); CHECK(frame(1) == 1);                     /* 0.25 s */
    { const uint32_t r = M + 0x1F0 + 96 * R8(M + 0x11E); W32(r + 0x44, 5); CHECK(frame(24) == 1); }
    W32(M + 0x14, BODY + 64); CHECK(frame(24) == 1); CHECK(frame(24) == 0);
    W32(REND + 0x114, RIG + 64); CHECK(frame(24) == 1); CHECK(frame(24) == 0);
    { static const uint32_t bad[] = { 0x7FC00000u, 0x7F800000u, 0xFFFFFFFFu, 0x7F000000u };
      for (int i = 0; i < 4; i++) for (int k = 0; k < 12; k++) {
          const uint32_t ea = M + 0xB0 + 16u * (uint32_t)(k / 3) + 4u * (uint32_t)(k % 3);
          t_due = 1; put_m(M + 0xB0, s_root); frame(24); t_due = 0;
          W32(ea, bad[i]); CHECK(frame(24) == 1);                     /* the new root is no place */
          put_m(M + 0xB0, s_root); CHECK(frame(24) == 1);             /* the old one was none */
          CHECK(frame(24) == 0);
      } }
    { float z[4][4]; memcpy(z, s_root, sizeof z); for (int i = 0; i < 3; i++) for (int k = 0; k < 3; k++) z[i][k] = 0; put_m(M + 0xB0, z); frame(24); put_m(M + 0xB0, s_root); CHECK(frame(24) == 1); }
    /* no layer */
    t_tier = WC_HIDDEN; t_due = 1;
    { const int w = n_walk; CHECK(frame(24) == 0 && n_walk == w + 1); t_due = 0; CHECK(frame(24) == 0 && n_walk == w + 1); t_due = 1; }
    t_layers = 0; const int none = n_none; CHECK(frame(24) == 0 && n_none == none + 1); t_layers = 1; CHECK(frame(24) == 1);
    /* hidden: its turns come and go without a pose, for 2 s; in view again it has one at once */
    { int poses = 0; const int w = n_walk; for (int i = 1; i <= 239; i++) { t_due = i % 8 == 0; poses += frame(12); } CHECK(poses == 0 && n_walk == w + 29); }
    CHECK(frame(12) == 1); t_due = 0; CHECK(frame(24) == 0); t_due = 1; t_tier = WC_FAR; CHECK(frame(24) == 1); t_due = 0;
    /* without the blend only hidden ones are held (this PC is not a small one) */
    t_blend = 0; CHECK(frame(24) == 1); t_tier = WC_WORLD; CHECK(frame(24) == 1); t_tier = WC_HIDDEN; CHECK(frame(24) == 0); t_blend = 1; t_tier = WC_WORLD; CHECK(frame(24) == 0);
    /* another thread */
    { static ppu_context c; c.thread_id = 2; c.gpr[3] = A; const int b = n_body; t_slot(&c, body_32C04); CHECK(n_body == b + 1); W8(A + 0x66C, 0); }
    /* more characters than the table has places: computed again, never somebody else's pose */
    for (uint32_t i = 0; i < 3 * LAST_N; i++) { last_t* l = last_of(0x2000000u + 0x680u * i, i); CHECK(l->a == 0x2000000u + 0x680u * i && !l->have); l->have = 1; l->now = i; }
    printf("pose_rate: %d poses, %d held walks, %d carried, bones after nine carries off by %.4f cm at most, %d wrong\n", n_body, n_walk, n_carry, e, n_bad);
    return n_bad != 0;
}
