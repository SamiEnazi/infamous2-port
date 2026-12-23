/* test_pc_debug_world.c -- the debug tool's look at the world on made-up game memory: the copy, the choice, the words, reading
 * while it is written. The clock and the smoothing are stand-ins here (their own tests check wc_explain and pcb_explain).
 * clang -std=gnu17 -O2 -msse4.1 -Wall -I engine/include -I engine tests/pc_debug/test_pc_debug_world.c engine/libs/video/pc_debug_things.c
 *       engine/libs/video/pc_debug.c engine/libs/video/pc_debug_report.c engine/libs/video/pc_stats.c -o t.exe -lpthread */
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include "../../engine/libs/game/inf2_debug_world.c"

static int s_checks, s_wrong;
#define CHECK(x, ...) do { s_checks++; if (!(x)) { if (s_wrong++ < 30) { printf("WRONG line %d: %s: ", __LINE__, #x); printf(__VA_ARGS__); printf("\n"); } } } while (0)

uint8_t* vm_base;
unsigned char g_ppu_st_pmap[1u << 20];
static void P32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
static void PF(uint32_t ea, float f) { uint32_t u; memcpy(&u, &f, 4); P32(ea, u); }

/* ---- stand-ins */
#define OBJ(k) (0x01000000u + (uint32_t)(k) * 0x400u)
#define VT(c)  (0x00931000u + (uint32_t)(c) * 0x40u)
static uint32_t s_nobj; static wc_why_t s_y[KEYS]; static int s_on = 1, s_drawn_matrix; static ppu_hook_fn s_set;
int wc_on(void) { return s_on; }
uint32_t wc_objects(uint32_t* k, uint32_t cap, int held) { (void)held; uint32_t n = s_nobj < cap ? s_nobj : cap; for (uint32_t i = 0; i < n; i++) k[i] = OBJ(i); return s_on ? n : 0; }
int wc_explain(uint32_t o, wc_why_t* y) { *y = s_y[(o - OBJ(0)) / 0x400u]; return 1; }
int wc_class(uint32_t vt) { return vt >= VT(0) && vt < VT(CLASSES) ? (int)((vt - VT(0)) / 0x40u) : -1; }
int pcb_explain(uint32_t n, float* s, uint32_t* l) { (void)n; *s = 0.25f; *l = 0; return PCB_SAY_BLENDED; }
int pcb_drawn_matrix(uint32_t n, int32_t j, float m[4][4]) { (void)j; if (!s_drawn_matrix || n != OBJ(0)) return 0; memset(m, 0, 64); m[3][0] = 777.0f; m[3][1] = 10.0f; m[3][2] = 20.0f; return 1; }
int ppu_hook_exists(uint32_t a) { return a == 0x002E7BECu; }
ppu_hook_fn ppu_hook_get(uint32_t a) { (void)a; return NULL; }
int ppu_hook_set(uint32_t a, ppu_hook_fn f) { (void)a; s_set = f; return 1; }
void ppu_hook_call(ppu_context* c, ppu_hook_body b) { b(c); }
static int s_body_ran; static void body(ppu_context* c) { (void)c; s_body_ran++; }

static uint32_t s_rand = 7; static float rnd(void) { s_rand = s_rand * 1664525u + 1013904223u; return (float)(s_rand >> 8) / 16777216.0f; }
enum { CAM = 0x00F00000u };
/* the camera at `eye`, turned by a around Z and b up */
static void put_camera(const float eye[3], float a, float b)
{
    const float x[3] = { cosf(a) * cosf(b), sinf(a) * cosf(b), sinf(b) }, y[3] = { -sinf(a), cosf(a), 0 };
    const float z[3] = { x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0] };
    P32(CAMERA_AT, CAM);
    for (uint32_t k = 0; k < 3; k++) { PF(CAM + 0x70 + 4 * k, x[k]); PF(CAM + 0x80 + 4 * k, y[k]); PF(CAM + 0x90 + 4 * k, z[k]); PF(CAM + 0xA0 + 4 * k, eye[k]); }
    PF(CAM + 0x2A8, 0.64f); PF(CAM + 0x2AC, 0.36f);
}
static void object(int k, int cls, float x, float y, float z, int tier, int why)
{
    const uint32_t o = OBJ(k);
    memset(vm_base + o, 0, 0x400);
    P32(o, VT(cls)); PF(o + 0xE0, x); PF(o + 0xE4, y); PF(o + 0xE8, z);
    memset(&s_y[k], 0, sizeof s_y[k]);
    s_y[k].tier = tier; s_y[k].why = why; s_y[k].vtable = VT(cls); s_y[k].by = WC_BY_NOBODY; s_y[k].every = 1;
}
static void name(int cls, uint32_t at, const char* s) { P32(CLASS_NAMES + 4u * (uint32_t)cls, at); strcpy((char*)vm_base + at, s); }
/* view and projection as the draw engine makes them (rsx_draw_engine.c eng_camera_send) */
static void vp_of(const pc_dbg_camera* c, float vp[16])
{
    const double n = 10, f = 1e6; double V[4][4] = { { 0 } }, P[4][4] = { { 0 } }; float M[16] = { 0 };
    for (int k = 0; k < 3; k++) { M[k] = c->ahead[k]; M[4 + k] = -c->right[k]; M[8 + k] = c->up[k]; M[12 + k] = c->eye[k]; }
    for (int r = 0; r < 3; r++) for (int q = 0; q < 3; q++) V[r][q] = M[q * 4 + r];
    for (int q = 0; q < 3; q++) V[3][q] = -(M[12] * M[q * 4] + M[13] * M[q * 4 + 1] + M[14] * M[q * 4 + 2]);
    V[3][3] = 1; P[1][0] = -1.0 / c->tan_x; P[2][1] = 1.0 / c->tan_y; P[0][2] = (f + n) / (f - n); P[3][2] = -2 * f * n / (f - n); P[0][3] = 1;
    for (int r = 0; r < 4; r++) for (int q = 0; q < 4; q++) { double a = 0; for (int k = 0; k < 4; k++) a += V[r][k] * P[k][q]; vp[r * 4 + q] = (float)a; }
}

static double secs_now_test(void) { struct timespec t; timespec_get(&t, TIME_UTC); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
static volatile int s_stop; static volatile long s_reads, s_torn;
static void* reader(void* a)
{
    (void)a;
    pc_dbg_world* w = malloc(sizeof *w);
    while (!s_stop) for (int b = 0; b < 3; b++) if (pc_dbg_world_get(w, b)) {
        s_reads++;
        for (int i = 0; i < w->n; i++) if (w->t[i].key != w->serial * 1000u + (uint32_t)i || w->n != (int)(w->serial % 150u)) { s_torn++; break; }
    }
    free(w);
    return NULL;
}

int main(void)
{
    vm_base = calloc(1, 0x04000000);
    memset(g_ppu_st_pmap, 0, sizeof g_ppu_st_pmap); memset(g_ppu_st_pmap + 0xF00, 1, 0x1100);       /* 0x00F00000 .. 0x01FFFFFF is the game's memory */
    static pc_dbg_world w;
    CHECK(!pc_dbg_world_get(&w, 0) && !pc_dbg_world_for_picture(&w), "nothing yet");
    name(9, 0x7ED380, "CNpc"); name(68, 0x7ED740, "CVehicle"); name(61, 0x7ED6E1, "CBreakable"); name(62, 0x7ED600, "Bad name!"); P32(CLASS_NAMES + 4 * 63, 0xFFFFFFF0u);
    name(64, 0x7ED640, "CAnEndlessNameThatNeverEverStopsAtAll");

    /* the hook: nothing while nobody looks */
    inf2_debug_world_install(); CHECK(s_set != NULL, "hooked");
    static ppu_context c; c.thread_id = 1;
    s_set(&c, body); CHECK(s_body_ran == 1 && !pc_dbg_world_get(&w, 0), "nobody looks: the game's call runs, no copy");
    g_pc_debug_world = 2; c.thread_id = 5; s_set(&c, body); CHECK(s_body_ran == 2 && !pc_dbg_world_get(&w, 0) && g_pc_debug_world == 2, "another thread");
    c.thread_id = 1; s_set(&c, body); CHECK(s_body_ran == 3 && pc_dbg_world_get(&w, 0) && g_pc_debug_world == 0, "one copy for the report");
    CHECK(w.n == 0 && !w.cam.ok, "no camera: nothing chosen (%d)", w.n);

    /* people, a car, a thing; who is where */
    const float eye[3] = { 100, 200, 300 };
    put_camera(eye, 0, 0);                              /* looks along +X; the left is +Y */
    object(0, 9, 1100, 200, 300, 0, WC_WHY_EVENT); s_y[0].by = 44; s_y[0].left = 1.5f;
    object(1, 9, 3100, 700, 300, 1, WC_WHY_IN_VIEW);
    object(2, 68, -5000, 200, 300, 3, WC_WHY_OUT_OF_VIEW);
    object(3, 61, 2100, 200, 300, 0, WC_WHY_EVENT); s_y[3].by = WC_BY_CALL; s_y[3].caller = (const void*)&main;
    object(4, 9, 600, NAN, 300, 0, WC_WHY_NO_PLACE);
    object(5, 9, 1e30f, 0, 0, 0, WC_WHY_NEAR);
    object(6, 62, 1500, 100, 300, 2, WC_WHY_FAR); object(7, 63, 1600, 100, 300, 2, WC_WHY_FAR); object(8, 64, 1700, 100, 300, 2, WC_WHY_FAR);
    object(9, 9, 1200, 0, 300, 0, WC_WHY_EVENT); s_y[9].by = WC_BY_HEALTH; P32(OBJ(9), 0xDEADBEECu);        /* freed: no class */
    s_nobj = 10;
    P32(OBJ(0) + 0x138, 0x01800000); P32(0x01800000, OBJ(0) + 0x130); P32(0x01800004, 7);
    P32(OBJ(1) + 0x138, 0x01800100); P32(0x01800100, OBJ(1) + 0x130); P32(0x01800104, 6);
    P32(OBJ(2) + 0x138, 0x01800200); P32(0x01800200, OBJ(1) + 0x130); P32(0x01800204, 7);       /* somebody else's body */
    P32(OBJ(3) + 0x138, 0x03000000);                    /* not the game's memory */
    inf2_debug_world_take();
    CHECK(pc_dbg_world_get(&w, 0) && w.clock && w.total == 10 && w.n == 8, "8 have a place: %d of %d", w.n, w.total);
    CHECK(w.cam.ok && w.cam.right[1] < -0.99f && w.cam.up[2] > 0.99f && fabsf(w.cam.tan_x - 0.64f) < 1e-6f, "the camera");
    CHECK(w.t[0].key == OBJ(0) && w.t[7].key == OBJ(2), "the nearest first, behind the camera last: %08X %08X", w.t[0].key, w.t[7].key);
    for (int i = 1; i < 7; i++) CHECK(w.t[i].dist >= w.t[i - 1].dist, "sorted at %d", i);
    CHECK(!strcmp(w.t[0].name, "CNpc") && w.t[0].kind == PCW_PERSON && w.t[0].body == PCW_BODY_AWAKE && w.t[0].dist > 999 && w.t[0].dist < 1001, "%s %d %d %f", w.t[0].name, w.t[0].kind, w.t[0].body, w.t[0].dist);
    for (int i = 0; i < w.n; i++) {
        const pc_dbg_thing* t = &w.t[i];
        if (t->key == OBJ(1)) CHECK(t->body == PCW_BODY_ASLEEP, "asleep");
        if (t->key == OBJ(2)) CHECK(t->body == PCW_BODY_UNKNOWN && t->kind == PCW_CAR && !strcmp(t->name, "CVehicle"), "another's body");
        if (t->key == OBJ(3)) CHECK(t->body == PCW_BODY_UNKNOWN && !strcmp(t->name, "CBreakable") && t->caller == (const void*)&main, "outside the game's memory");
        if (t->key == OBJ(6)) CHECK(!strcmp(t->name, "Bad"), "a name ends where it is none: %s", t->name);
        if (t->key == OBJ(7)) CHECK(!t->name[0], "no name behind a wild address");
        if (t->key == OBJ(8)) CHECK(strlen(t->name) == 27, "cut: %s", t->name);
        if (t->key == OBJ(9)) CHECK(!t->vtable && t->cls == -1 && !t->name[0] && t->drawn == PCB_SAY_NO_PLACE && t->kind == PCW_THING, "freed");
    }
    CHECK(w.tiers[PCW_PERSON][0] == 3 && w.tiers[PCW_PERSON][1] == 1 && w.tiers[PCW_CAR][3] == 1 && w.tiers[PCW_THING][2] == 3 && w.tiers[PCW_THING][0] == 2, "all are counted");
    CHECK(w.by[2 + 44] == 1 && w.by[0] == 1 && w.by[1] == 1 && w.whys[PCW_PERSON][WC_WHY_EVENT] == 1 && w.whys[PCW_THING][WC_WHY_EVENT] == 2, "and by whom");
    s_drawn_matrix = 1; inf2_debug_world_take(); pc_dbg_world_get(&w, 0);
    { int at = 0; for (int i = 0; i < w.n; i++) if (w.t[i].key == OBJ(0)) at = i; CHECK(w.t[at].at[0] == 777.0f, "where the picture has it"); }
    s_drawn_matrix = 0;

    /* the camera of the picture: from the matrix, and the copy that goes with it */
    for (int k = 0; k < 300; k++) {
        const float e[3] = { (rnd() - 0.5f) * 2e5f, (rnd() - 0.5f) * 2e5f, rnd() * 2e4f };
        put_camera(e, rnd() * 6.28f, (rnd() - 0.5f) * 2.0f); inf2_debug_world_take(); pc_dbg_world_get(&w, 0);
        float vp[16]; pc_dbg_camera q; vp_of(&w.cam, vp);
        CHECK(pc_dbg_camera_from(vp, 0.64f, 0.36f, &q), "a camera");
        float d = 0; for (int a = 0; a < 3; a++) d += fabsf(q.eye[a] - w.cam.eye[a]) + 1000.0f * (fabsf(q.right[a] - w.cam.right[a]) + fabsf(q.up[a] - w.cam.up[a]) + fabsf(q.ahead[a] - w.cam.ahead[a]));
        CHECK(d < 1.0f, "the same camera: %f cm off", d);
    }
    static pc_dbg_world a, b;
    put_camera(eye, 0.0f, 0); inf2_debug_world_take(); pc_dbg_world_get(&a, 0);
    put_camera(eye, 0.1f, 0); inf2_debug_world_take();
    put_camera(eye, 0.2f, 0); inf2_debug_world_take(); pc_dbg_world_get(&b, 0);
    CHECK(pc_dbg_world_for_picture(&w) && w.serial == b.serial - 1, "without the picture's camera: the one before");
    float vp[16]; vp_of(&a.cam, vp); pc_dbg_world_shown(vp, 0.64f, 0.36f);
    CHECK(pc_dbg_world_for_picture(&w) && w.serial == a.serial, "the picture is two frames old: %u, not %u", w.serial, a.serial);
    vp_of(&b.cam, vp); pc_dbg_world_shown(vp, 0.64f, 0.36f); CHECK(pc_dbg_world_for_picture(&w) && w.serial == b.serial, "the newest");
    vp[0] = NAN; pc_dbg_world_shown(vp, 0.64f, 0.36f); CHECK(pc_dbg_world_for_picture(&w) && pc_dbg_camera_ok(&w.cam), "a broken matrix is not taken");
    memset(vm_base + CAM, 0xFF, 0x400); inf2_debug_world_take(); pc_dbg_world_get(&w, 0); CHECK(!w.cam.ok && !w.n && w.total == 10, "a camera of NaNs: counted, not placed");
    P32(CAMERA_AT, 0x03000000); inf2_debug_world_take(); CHECK(pc_dbg_world_get(&w, 0) && !w.cam.ok, "a camera outside");

    /* many: the nearest on the screen, whoever they are */
    put_camera(eye, 0, 0); s_nobj = 6000;
    for (int k = 0; k < 6000; k++) object(k, 9, (rnd() - 0.5f) * 40000, (rnd() - 0.5f) * 40000, 300 + (rnd() - 0.5f) * 500, (int)(rnd() * 4), (int)(rnd() * PCW_WHY_N));
    inf2_debug_world_take(); pc_dbg_world_get(&w, 0);
    CHECK(w.n == PC_DBG_THINGS && w.total == 6000, "%d", w.n);
    int seen = 0, nearer = 0; float far = 0;
    for (int i = 0; i < w.n; i++) { float r[4], z; if (pc_dbg_box(&w.cam, w.t[i].at, 100, 100, 100, r, &z)) { seen++; if (w.t[i].dist > far) far = w.t[i].dist; } }
    for (int k = 0; k < 6000; k++) { float p[3], r[4], z; place(OBJ(k) + 0xE0, p); const float d = sqrtf((p[0] - eye[0]) * (p[0] - eye[0]) + (p[1] - eye[1]) * (p[1] - eye[1]) + (p[2] - eye[2]) * (p[2] - eye[2])); if (pc_dbg_box(&w.cam, p, 100, 100, 100, r, &z) && d < far) nearer++; }
    CHECK(seen == PC_DBG_THINGS && nearer == PC_DBG_THINGS - 1, "%d on the screen, %d nearer than the last", seen, nearer);
    printf("a copy of 6000 objects: %.0f us here (stand-ins)\n", w.cost_us);

    /* the words: every reason, every way it is drawn, closed strings */
    for (int y = -1; y <= PCW_WHY_N; y++) for (int d = 0; d <= PCW_SAY_N; d++) {
        pc_dbg_thing t = w.t[0]; t.why = (uint8_t)y; t.drawn = (uint8_t)d; t.left = 1.25f; t.by = 12; char s[200], small[9];
        pc_dbg_why_text(&t, s, sizeof s); CHECK(s[0] && s[strlen(s) - 1] == (y < 0 || y >= PCW_WHY_N ? '?' : '.'), "reason %d: %s", y, s);
        if (!d && y >= 0 && y < PCW_WHY_N) printf("  %-34s %s\n", pc_dbg_why_short(y), s);
        pc_dbg_drawn_text(&t, s, sizeof s); CHECK(s[0], "drawn %d", d);
        pc_dbg_why_text(&t, small, sizeof small); CHECK(strlen(small) < sizeof small, "cut"); pc_dbg_drawn_text(&t, small, sizeof small); CHECK(strlen(small) < sizeof small, "cut");
    }
    static char text[200000]; pc_dbg_text rt = { text, sizeof text, 0 };
    pc_dbg_report_world(&rt, &w); CHECK(rt.n > 10000 && rt.n < sizeof text - 1 && !strstr(text, "nan") && strstr(text, "CNpc"), "%zu", rt.n);
    rt.n = 0; pc_dbg_report_world(&rt, NULL); CHECK(strstr(text, "not known"), "no copy");
    { char tiny[64]; pc_dbg_text tt = { tiny, sizeof tiny, 0 }; pc_dbg_report_world(&tt, &w); CHECK(strlen(tiny) == 63, "a full buffer is closed"); }
    s_on = 0; inf2_debug_world_take(); pc_dbg_world_get(&w, 0); rt.n = 0; pc_dbg_report_world(&rt, &w); CHECK(!w.clock && strstr(text, "is off"), "the clock is off");

    /* read while it is written */
    #define WRITE_ONE() do { pc_dbg_world* o = pc_dbg_world_next(); o->n = (int)(o->serial % 150u); for (int i = 0; i < o->n; i++) o->t[i].key = o->serial * 1000u + (uint32_t)i; pc_dbg_world_done(); } while (0)
    for (int k = 0; k < 4; k++) WRITE_ONE();            /* the copies from above are gone */
    pthread_t th[3]; for (int i = 0; i < 3; i++) pthread_create(&th[i], NULL, reader, NULL);
    const double until = secs_now_test();
    for (int k = 0; secs_now_test() - until < 3.0; k++) { WRITE_ONE(); if (k % 64 == 0) sched_yield(); }
    s_stop = 1; for (int i = 0; i < 3; i++) pthread_join(th[i], NULL);
    CHECK(s_reads > 1000 && !s_torn, "%ld read, %ld torn", s_reads, s_torn);
    printf("%ld copies read while they were written, %ld torn\n%d checks, %d wrong\n", s_reads, s_torn, s_checks, s_wrong);
    return s_wrong != 0;
}
