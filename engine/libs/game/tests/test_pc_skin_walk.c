/* test_pc_skin_walk.c -- who is followed (../pc_skin.c, pc_skin_walk) on the host: no game, no GPU, under a second. Made-up
 * characters in "guest memory" as the game lays them out: some on the world clock, some only in the world's tick lists, Cole.
 * Each drawn frame flips the descriptors' halves, walks, and draws pieces as the job workers do.
 *     python -I test_pc_blend_run.py --test test_pc_skin_walk.c */
#include "../pc_skin.c"

static int s_pass, s_fail;
#define OK(c, ...) do { if (c) s_pass++; else { s_fail++; if (s_fail < 40) { printf("[FAIL] line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

/* the guns are not there either (../pc_gun_model.c) */
volatile uint32_t g_pc_gun_bones;
void pc_gun_model_shot(uint32_t ea, float* palette, uint32_t bones) { (void)ea; (void)palette; (void)bones; }
int pc_gun_model_mine(uint32_t ea) { (void)ea; return 0; }
/* first person is off here (../pc_fp.c) */
volatile int g_pc_fp_body;
void pc_fp_walk(void) {}
int pc_fp_own(uint32_t cur, uint32_t bones, const float** rows) { (void)cur; (void)bones; (void)rows; return 0; }

#define GUEST (64u << 20)
uint8_t* vm_base;
static uint32_t s_brk = 0x00B00000u;
static uint32_t galloc(uint32_t n) { const uint32_t ea = s_brk; s_brk += (n + 127u) & ~127u; if (s_brk > GUEST) { printf("guest memory full\n"); exit(2); } return ea; }
static void W32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
static void W16(uint32_t ea, uint32_t v) { vm_base[ea] = (uint8_t)(v >> 8); vm_base[ea + 1u] = (uint8_t)v; }
static void WF(uint32_t ea, float f) { uint32_t u; memcpy(&u, &f, 4); W32(ea, u); }

static struct { uint32_t at; ppu_hook_fn fn; } s_hooks[8];
static int s_nhooks, s_pcb;
int ppu_hook_exists(uint32_t a) { (void)a; return 1; }
int ppu_hook_set(uint32_t a, ppu_hook_fn f) { s_hooks[s_nhooks].at = a; s_hooks[s_nhooks++].fn = f; return 1; }
ppu_hook_fn ppu_hook_get(uint32_t a) { for (int i = 0; i < s_nhooks; i++) if (s_hooks[i].at == a) return s_hooks[i].fn; return NULL; }
void ppu_hook_call(ppu_context* c, ppu_hook_body b) { b(c); }
static ppu_context s_ctx;
static void nothing(ppu_context* c) { (void)c; }

/* the clock: the objects in s_on_clock */
static uint32_t s_on_clock[64], s_clocked;
int wc_on(void) { return 1; }
int wc_tier(uint32_t o) { (void)o; return 1; }
float wc_alpha(uint32_t o) { (void)o; return 1.0f; }
static int clocked(uint32_t o) { for (uint32_t i = 0; i < s_clocked; i++) if (s_on_clock[i] == o) return 1; return 0; }
uint32_t wc_serial(uint32_t o) { return clocked(o) ? 7u : 0u; }
uint32_t wc_objects(uint32_t* k, uint32_t cap, int held) { (void)held; uint32_t n = 0; for (; n < s_clocked && n < cap; n++) k[n] = s_on_clock[n]; return n; }
int wc_class(uint32_t vt) { return vt >= 0x00900000u && vt < 0x00900000u + 4u * 0x200u ? (int)((vt - 0x00900000u) / 4u) : -1; }
int pcb_on(void) { return s_pcb; }
int pcb_skin(uint32_t node, pcb_skin_t* out) { (void)node; (void)out; return 0; }
uint32_t pcb_clock(uint32_t node) { return node; }

#define BONES 20u
static uint32_t s_world, s_mgr, s_len[2];
static uint32_t body_new(int cls)
{
    const uint32_t m = galloc(0x400) + 0u, inst = galloc(0x80), body = galloc(0x200), sk = galloc(16), anim = galloc(0x700);
    W32(m, 0x00900000u + 4u * (uint32_t)cls); W32(m + 0x14u, body); W32(body + 0x110u, sk); W16(sk + 2u, BONES);
    W32(m + 0x128u, inst); W32(inst + 0x50u, m); W32(m + 0x190u, anim); W32(anim + 0x618u, m); vm_base[anim + 0x610u] = 0xFF;
    for (uint32_t i = 0; i < 2u; i++) { W32(m + 0x1F0u + 96u * i + 0x40u, 0xFFFFFFFFu); W32(m + 0x1F0u + 96u * i + 0x48u, galloc(48u * BONES)); }
    return m;
}
static uint32_t s_poses;
static uint32_t pal(uint32_t m) { return R32(m + 0x1F0u + 96u * vm_base[m + 0x11Eu] + 0x48u); }
static void fill(uint32_t m) { for (uint32_t k = 0; k < 12u * BONES; k++) WF(pal(m) + 4u * k, (float)(s_poses % 1000u) + (float)k * 0.25f); }
static void pose(uint32_t m)
{
    vm_base[m + 0x11Eu] ^= 1u; s_poses++;
    const uint32_t rec = m + 0x1F0u + 96u * vm_base[m + 0x11Eu];
    for (uint32_t r = 0; r < 4u; r++) for (uint32_t k = 0; k < 4u; k++) WF(rec + 16u * r + 4u * k, r == k ? 1.0f : 0.0f);
    W32(rec + 0x40u, s_poses); W32(rec + 0x44u, s_poses * 10u);
    fill(m);
}
static void list_add(uint32_t w, uint32_t m) { const uint32_t at = s_world + 51216u + 20u * w; W32(R32(at + 4u) + 4u * s_len[w]++, m + 0xA0u); W32(at + 8u, s_len[w]); }
static void frame_begin(void)
{
    W32(JOB2_HALF, R32(JOB2_HALF) ^ 1u);
    ppu_hook_get(0x00351738u)(&s_ctx, nothing);
    pc_skin_frame_done();
    s_ctx.thread_id = 1;
    ppu_hook_get(0x002E7BECu)(&s_ctx, nothing);
    if (s_pcb) pc_skin_walk();                    /* (pc_blend.c's hook) */
}
/* a piece of m, as a worker draws it: 1 = from its pose, and that is the palette's own numbers */
static int piece(uint32_t m)
{
    pc_skin_ref r;
    if (!pc_skin_find(0, pal(m), 48u * BONES, &r)) return 0;
    int same = 1;
    for (uint32_t k = 0; k < 12u * BONES; k++) same &= r.c[k] == RF(pal(m) + 4u * k);
    OK(same && r.bones == BONES, "another pose than the palette");
    return 1;
}
static uint64_t looks(void) { return s_n[N_LOOKS]; }

int main(void)
{
    vm_base = (uint8_t*)calloc(1, GUEST);
    const uint32_t bytes = pc_skin_pool_bytes();
    void* gpu = malloc(bytes);
    if (!vm_base || !gpu) return 2;
    W32(0x009AE65Cu, 0x009B8000u); s_world = galloc(60000); W32(0x009B8000u - 0x7FDCu, s_world);
    for (uint32_t w = 0; w < 2u; w++) W32(s_world + 51216u + 20u * w + 4u, galloc(4u * 4096u));
    s_mgr = galloc(384u * 4u); W32(0x0099F698u, s_mgr); { const uint32_t p = galloc(256); for (uint32_t i = 0; i < 4u; i++) W32(s_mgr + 384u * i + 0x80u, p); }
    pc_skin_install();
    pc_skin_pool(gpu, 100u, bytes);
    { pc_skin_ref r; pc_skin_find(0, 0x00B00000u, 48u, &r); }       /* the mesh store asks for poses */

    uint32_t man[8], story[4], plain = body_new(3), empty = body_new(9);
    for (int i = 0; i < 8; i++) { man[i] = body_new(9); pose(man[i]); s_on_clock[s_clocked++] = man[i]; list_add(0, man[i]); }
    for (int i = 0; i < 300; i++) { const uint32_t o = body_new(100); pose(o); list_add(i & 1, o); }      /* others, never drawn */
    for (int i = 0; i < 4; i++) { story[i] = body_new(8 + i); pose(story[i]); if (i) list_add(i & 1, story[i]); }
    W32(COLE_AT, story[0]);                       /* (Cole is found without a list) */
    pose(plain); s_on_clock[s_clocked++] = plain; s_on_clock[s_clocked++] = empty;
    for (uint32_t f = 0; f < 10u; f++) frame_begin();   /* (the first change turns it on; one pass was for the word above) */
    const uint64_t first = looks();

    for (int i = 0; i < 8; i++) OK(piece(man[i]), "man %d is not followed", i);
    OK(!piece(plain), "class 3 has no pose"); OK(!piece(empty), "a record never filled");
    for (int i = 0; i < 4; i++) OK(!piece(story[i]), "story %d known before anybody drew it", i);
    frame_begin();
    OK(looks() - first == 1 && s_more_n == 4, "looked %llu times, %u found", (unsigned long long)(looks() - first), s_more_n);
    for (int i = 0; i < 4; i++) OK(piece(story[i]), "story %d not found", i);
    /* nobody's palette and those of plain and empty: one pass, then none for 600 walks */
    const uint32_t nobody = galloc(4096);
    const uint64_t before = looks();
    for (int f = 0; f < 500; f++) {
        for (int i = 0; i < 4; i++) if (f % (i + 1) == 0) pose(story[i]);
        for (int i = 0; i < 8; i++) if (f % 4 == i % 4) pose(man[i]);
        frame_begin();
        pc_skin_ref r;
        OK(!pc_skin_find(0, nobody, 48u, &r), "nobody has a pose"); piece(plain); piece(empty);
        OK(!pc_skin_find(0, nobody + 256u, 0u, &r), "a look at an old word");
        for (int i = 0; i < 8; i++) OK(piece(man[i]), "frame %d: man %d", f, i);
        for (int i = 0; i < 4; i++) OK(piece(story[i]), "frame %d: story %d", f, i);
        s_pcb = f > 250;
    }
    OK(looks() - before <= 2, "looked %llu times for the same nobodies", (unsigned long long)(looks() - before));
    OK(!s_ask[((nobody + 256u) >> 4) * 2654435761u >> 26] || s_ask[((nobody + 256u) >> 4) * 2654435761u >> 26] != nobody + 256u, "a look was followed up");

    /* the pose job is still out: not named until its token is done */
    for (int g = 0; g < 2; g++) {
        const uint32_t m = g ? story[1] : man[2], a = R32(m + 0x190u), mgr = s_mgr + 384u * 2u, cnt = R32(mgr + 0x80u) + 0x40u + 16u * (uint32_t)g;
        pose(m);
        vm_base[a + 0x610u] = 2; vm_base[a + 0x611u] = 77; W16(a + 0x612u, 50); vm_base[a + 0x66Cu] = 1;
        vm_base[mgr + 0xB8u] = g ? 0 : 77; vm_base[mgr + 0xD4u] = g ? 77 : 0;
        for (uint32_t i = 1; i < 8u; i++) W16(cnt + 2u * i, 60);
        W16(cnt + 6u, 49);
        frame_begin(); OK(!piece(m), "its job is out, but its palette was taken"); OK(piece(man[3]), "somebody else");
        W16(cnt + 6u, 50); fill(m);
        frame_begin(); OK(piece(m), "its job is done");
        pose(m); W16(a + 0x612u, 99); vm_base[mgr + 0xB8u] = vm_base[mgr + 0xD4u] = 1;
        frame_begin(); OK(piece(m), "the group is gone: done");
        vm_base[a + 0x66Cu] = 0; vm_base[a + 0x610u] = 0xFF;
    }
    /* an object that ends is dropped; one that is not drawn for a while too, and found again when it is */
    W32(R32(story[3] + 0x128u) + 0x50u, 0);
    frame_begin(); OK(s_more_n == 3, "%u left", s_more_n);
    for (uint32_t f = 0; f < CH_IDLE + 5u; f++) { for (int i = 0; i < 3; i++) pose(story[i]); frame_begin(); OK(piece(story[0]) && piece(story[1]), "drawn all the time"); }
    OK(s_more_n == 2, "%u after a while, 2 are drawn", s_more_n);
    int waited = 0;
    for (; waited < 20; waited++) { pose(story[2]); frame_begin(); if (piece(story[2])) break; }
    OK(waited >= 1 && waited <= (int)LOOK_EACH + 1 && s_more_n == 3, "found again after %d frames, %u", waited, s_more_n);
    OK(s_n[N_BAD] == 0 && s_n[N_NOROOM] == 0, "bad %llu, no room %llu", (unsigned long long)s_n[N_BAD], (unsigned long long)s_n[N_NOROOM]);
    printf("%d passed, %d failed\n", s_pass, s_fail);
    return s_fail != 0;
}
