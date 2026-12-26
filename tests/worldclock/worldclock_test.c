/* The world clock (engine/libs/game/inf2_worldclock.c) without the game: the file itself, over a small guest memory with a
 * clock, a camera, Cole and objects the test moves. Run by test_worldclock.py. */
#include "../../engine/libs/game/inf2_worldclock.c"
#include <pthread.h>

uint8_t* vm_base;
volatile uint32_t g_inf2_ped_mgr;
unsigned char g_ppu_st_pmap[1u << 20];
static double s_ms;
static ppu_hook_fn s_hook;
static int s_bodies;
unsigned long long ps3_ms_now(void) { return (unsigned long long)s_ms; }
void ppu_store_pm_recheck(uint32_t ea, uint32_t n) { (void)ea; (void)n; }
void ppu_lean_st32(uint32_t ea, uint32_t v) { *(u32u*)(vm_base + ea) = __builtin_bswap32(v); }
int ppu_hook_exists(uint32_t a) { return a == 0x0030A038u; }
int ppu_hook_set(uint32_t a, ppu_hook_fn f) { (void)a; s_hook = f; return 1; }
ppu_hook_fn ppu_hook_get(uint32_t a) { (void)a; return NULL; }
void ppu_hook_call(ppu_context* c, ppu_hook_body b) { (void)c; (void)b; s_bodies++; }

static int s_fails;
#define CHECK(x, ...) do { if (!(x)) { if (s_fails++ < 40) { printf("FAIL line %d: %s: ", __LINE__, #x); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static void P32(uint32_t ea, uint32_t v) { *(u32u*)(vm_base + ea) = __builtin_bswap32(v); }
static void PF(uint32_t ea, float f) { P32(ea, asu(f)); }

/* ---- the world ---- */
#define OBJ(k) (0x01000000u + (uint32_t)(k) * 0x2000u)
#define COLE 0x00F00000u
#define CAMERA 0x00F10000u
#define PEDS 0x00F30000u
#define TRAFFIC 0x00F40000u
static uint32_t vt_of(int id) { return 0x00941000u + (uint32_t)id * 0x20u; }
static void class_make(int id)
{
    const uint32_t base = 0x009B9AACu, code = 0x20000u + 32u * (uint32_t)id, desc = 0x00950000u + 8u * (uint32_t)id, rec = 0x00980000u + 72u * (uint32_t)id;
    P32(TOC - 0x77FCu, base); P32(base + 4u * (uint32_t)id, rec); P32(rec + 4, (uint32_t)id);
    P32(code, 0xFBC1FFF0u); P32(code + 4, 0x83C28804u); P32(code + 8, 0x807E0000u | 4u * (uint32_t)id); P32(code + 12, 0xEBC1FFF0u); P32(code + 16, 0x4E800020u);
    P32(desc, code); P32(vt_of(id) + 0x10u, desc);
}
static void place(uint32_t o, float x, float y, float z) { PF(o + 0xE0, x); PF(o + 0xE4, y); PF(o + 0xE8, z); }
static void object(uint32_t o, int id, float x, float y)
{
    memset(vm_base + o, 0, 0x2000);
    P32(o, vt_of(id)); place(o, x, y, 0);
    if (id == 9) { P32(o + 0x12B0, 30); P32(o + 0x12AC, 0x2D4); PF(o + 0x7F0, 100.0f); }
}
/* the camera at the origin, looking along the angle a; half the picture is 45 degrees wide, 20 high */
static void camera(float a)
{
    const float h = 0.785398f, v = 0.35f;
    PF(CAMERA + 0x70, cosf(a)); PF(CAMERA + 0x74, sinf(a)); PF(CAMERA + 0x78, 0);
    const float n[4][3] = { { -sinf(a - h), cosf(a - h), 0 }, { sinf(a + h), -cosf(a + h), 0 },
                            { cosf(a) * sinf(v), sinf(a) * sinf(v), cosf(v) }, { cosf(a) * sinf(v), sinf(a) * sinf(v), -cosf(v) } };
    for (int p = 0; p < 4; p++) for (int k = 0; k < 4; k++) PF(CAMERA + 0x200 + 16 * p + 4 * k, k < 3 ? n[p][k] : 0.0f);
    PF(CAMERA + 0x2AC, 0.36f);
}
static uint64_t s_tb = 79800000ull * 100;
static int s_play = 1;
static int s_cars_30 = 1;                               /* PS3_PC_WORLDCLOCK_CARS */
static double s_world_t, s_real_t;
/* the game's 0x89610 */
static void tick(float real, float s0, float s1, float s2)
{
    s_tb += (uint64_t)((double)real * 79800000.0) + 1u;
    P32(CLOCK + 0xE0, (uint32_t)(s_tb >> 32)); P32(CLOCK + 0xE4, (uint32_t)s_tb);
    PF(CLOCK, real);
    PF(CLOCK + 0x08, real * s0); PF(CLOCK + 0x10, s0); PF(CLOCK + 0x18, real * s1); PF(CLOCK + 0x20, s1); PF(CLOCK + 0x28, real * s2); PF(CLOCK + 0x30, s2);
    s_ms += real * 1000.0; s_world_t += (double)(real * s0); s_real_t += real;
    ps3_title_view_mark(s_play, (unsigned long long)s_ms);
}
static void managed(int from, int n)                    /* these are the pedestrian manager's */
{
    for (int k = 0; k < n; k++) P32(PEDS + 0x1000u + 48u * (uint32_t)k + 0x20u, OBJ(from + k));
    P32(PEDS + 0x180, PEDS + 0x1000); P32(PEDS + 0x184, (uint32_t)n);
    g_inf2_ped_mgr = PEDS;
}
static void clear(void)
{
    while (s_n) row_remove(s_n - 1);
    for (int e = 0; e < g_n; e++) if (g_key[e] && g_lead[e] >= 0) wc_forget(g_key[e]);
    CHECK(!g_live, "%d entries of groups left", g_live);
    for (uint32_t h = 0; h < SLOTS; h++) CHECK(!s_slot[h], "slot %u left", h);
    s_npeds = s_ncars = 0; g_inf2_ped_mgr = 0; s_play = 1; camera(0); s_delta = 0;
}
static uint32_t s_rand = 12345;
static float rnd(void) { s_rand = s_rand * 1664525u + 1013904223u; return (float)(s_rand >> 8) / 16777216.0f; }

static int s_rigid = 1, s_skins = 1;
static int rigid_on(void) { return s_rigid; }
static int skins_on(void) { return s_skins; }
/* joints and a draw instance, with a skin or without; inst 0: not drawn yet */
static void model(uint32_t o, uint32_t joints, int inst, int skin) { P32(o + 0xFC, joints); P32(o + 0x128, inst ? o + 0x1C00u : 0u); P32(o + 0x1C50, o); P32(o + 0x1C04, skin ? 0x00FF0000u : 0u); }

/* ---- wc_explain: its reason fits the tier of everything on the clock, and asking changes nothing ---- */
static uint64_t s_asked_why, s_why_seen[32];
static int why(uint32_t o) { wc_why_t w; wc_explain(o, &w); return w.why; }
static uint64_t rows_sum(void)
{
    uint64_t h = 1469598103934665603ull;
    #define SUM(a) for (size_t b = 0; b < sizeof a[0] * s_n; b++) h = (h ^ ((const uint8_t*)a)[b]) * 1099511628211ull
    SUM(o_ran); SUM(o_latch); SUM(o_ask); SUM(o_game); SUM(o_real); SUM(o_seen); SUM(o_asked); SUM(o_placed); SUM(o_hold); SUM(o_hot); SUM(o_steady);
    SUM(o_alpha); SUM(o_tier); SUM(o_due); SUM(o_flags); SUM(o_up); SUM(o_down); SUM(o_serial); SUM(o_by); SUM(o_caller);
    #undef SUM
    return h ^ s_n ^ (uint64_t)g_n << 32;
}
static void reasons(const char* where)
{
    static const char tiers[] = { [WC_WHY_SCENE] = 1, [WC_WHY_EVENT] = 1, [WC_WHY_RIDDEN] = 1, [WC_WHY_STORY] = 1, [WC_WHY_NO_PLACE] = 1, [WC_WHY_KIND] = 1,
        [WC_WHY_NO_BLEND] = 1, [WC_WHY_NO_SKIN_BLEND] = 1, [WC_WHY_DRIVING] = 1, [WC_WHY_TARGET] = 1, [WC_WHY_FIGHT] = 1, [WC_WHY_NEAR] = 1,
        [WC_WHY_ON_PARENT] = 15, [WC_WHY_PARENT_UNKNOWN] = 1, [WC_WHY_GOING_DOWN] = 7, [WC_WHY_STEADY] = 2, [WC_WHY_KEPT_WORLD] = 2, [WC_WHY_IN_VIEW] = 2,
        [WC_WHY_FAR] = 4, [WC_WHY_OUT_OF_VIEW] = 8 };     /* bit = tier */
    const uint64_t was = rows_sum();
    for (uint32_t i = 0; i < s_n; i++) {
        wc_why_t w;
        CHECK(wc_explain(o_key[i], &w), "%s: it is on the clock", where);
        CHECK(w.tier == o_tier[i] && (tiers[w.why] >> w.tier & 1), "%s: %08X has tier %d, the reason is %d (up %d, down %d, flags %X, kind %d)", where, o_key[i], w.tier, w.why,
              o_up[i], o_down[i], o_flags[i], o_kind[i]);
        CHECK(w.left >= 0.0f && w.left <= 30.6f && w.since >= 0.0f && w.every >= 1u, "%s: left %f, since %f, every %u", where, w.left, w.since, w.every);
        s_asked_why++; s_why_seen[w.why & 31]++;
    }
    CHECK(rows_sum() == was, "%s: asking why changed the clock", where);
}

/* ---- 1. rates, time, load, starvation ---- */
enum { PEOPLE = 240 };
static void rates(double fps, float jitter)
{
    clear();
    /* 0..59 near, 60..119 in view 22..36 m, 120..179 in view 49..77 m, 180..239 behind, past 45 m */
    for (int k = 0; k < PEOPLE; k++) {
        const int g = k / 60;
        const float d = (g == 0 ? 3.0f + 4.0f * rnd() : g == 1 ? 22.0f + 14.0f * rnd() : g == 2 ? 49.0f + 28.0f * rnd() : 50.0f + 40.0f * rnd()) * 100.0f;
        float a = (rnd() - 0.5f) * 0.8f;
        if (fabsf(a) < 0.12f) a = 0.2f;                 /* not under the crosshair */
        if (g == 3) a += 3.14159f;
        object(OBJ(k), 9, d * cosf(a), d * sinf(a));
    }
    managed(0, PEOPLE);
    static double sum[PEOPLE], first[PEOPLE], last[PEOPLE];
    static int count[PEOPLE], tier[PEOPLE], flips[PEOPLE];
    static uint32_t serial[PEOPLE], serial0[PEOPLE];
    static float alpha[PEOPLE];
    double worst_gap[4] = { 0 };
    memset(count, 0, sizeof count); memset(sum, 0, sizeof sum); memset(flips, 0, sizeof flips);
    uint64_t load[4] = { 0 }; int most[4] = { 0 }, frames = 0;
    const int settle = (int)(6.0 * fps), total = settle + (int)(20.0 * fps);
    double start = 0;
    for (int f = 0; f < total; f++) {
        const float dt = (float)((1.0 / fps) * (1.0 + jitter * (rnd() - 0.5f)));
        tick(dt, 1, 1, 1);
        wc_frame();
        if (f == settle) start = s_world_t;
        int now[4] = { 0 };
        for (int k = 0; k < PEOPLE; k++) {
            float a = -1, b = -1, c = -1;
            const uint32_t o = OBJ(k);
            const int p = k % 3 == 0 ? wc_peek(o) : k % 3 == 1 ? wc_turn(o) : -1;
            const int due = wc_due(o, &a);
            CHECK(wc_due(o, &b) == due && wc_due(o, &c) == due && asu(a) == asu(b) && asu(a) == asu(c), "asked twice: another answer");
            CHECK(p < 0 || p == due, "peek %d due %d", p, due);
            const int t = wc_tier(o);
            const uint32_t s = wc_serial(o); const float al = wc_alpha(o);
            CHECK(al >= 0 && al <= 1, "alpha %f", al);
            if (f > settle) {
                if (t != tier[k]) flips[k]++;
                if (s == serial[k]) CHECK(al >= alpha[k] - 1e-4f, "alpha back %f -> %f", alpha[k], al);
                if (f > settle + 1) CHECK((s != serial[k]) == due, "serial %u -> %u, due %d", serial[k], s, due);
                if (t == 0) CHECK(al == 1.0f, "near: alpha %f", al);
            }
            tier[k] = t; serial[k] = s; alpha[k] = al;
            if (f < settle) { last[k] = s_world_t; if (due) first[k] = s_world_t; continue; }
            if (f == settle) { serial0[k] = s; if (!due) last[k] = first[k]; else last[k] = s_world_t; first[k] = last[k]; continue; }
            if (due) {
                sum[k] += a; count[k]++; now[t]++;
                if (s_world_t - last[k] > worst_gap[t]) worst_gap[t] = s_world_t - last[k];
                last[k] = s_world_t;
            }
        }
        if (f > settle) { frames++; for (int t = 0; t < 4; t++) { load[t] += (uint64_t)now[t]; if (now[t] > most[t]) most[t] = now[t]; } }
    }
    reasons("rates");
    for (int k = 0; k < PEOPLE; k++) {
        static const int by_place[4] = { WC_WHY_NEAR, WC_WHY_IN_VIEW, WC_WHY_FAR, WC_WHY_OUT_OF_VIEW };
        const int y = why(OBJ(k));
        CHECK(y == by_place[k / 60], "object %d: reason %d", k, y);
    }
    const double time = s_world_t - start;
    const double want[4] = { fps, 30, 15, 7.5 };
    double lo[4] = { 1e9, 1e9, 1e9, 1e9 }, hi[4] = { 0 }; int n[4] = { 0 };
    for (int k = 0; k < PEOPLE; k++) {
        const int g = k / 60; const double rate = count[k] / time;
        CHECK(tier[k] == g, "object %d in tier %d, not %d", k, tier[k], g);
        CHECK(!flips[k], "object %d changed tier %d times", k, flips[k]);
        CHECK(fabs(sum[k] - (last[k] - first[k])) < 2e-4 * time, "object %d: steps %.5f of %.5f s", k, sum[k], last[k] - first[k]);
        CHECK((int)(serial[k] - serial0[k]) == count[k], "object %d: serial +%d, %d updates", k, (int)(serial[k] - serial0[k]), count[k]);
        if (rate < lo[g]) lo[g] = rate;
        if (rate > hi[g]) hi[g] = rate;
        n[g]++;
    }
    printf("%5.0f fps%s:", fps, jitter > 0 ? " uneven" : "");
    for (int t = 0; t < 4; t++) {
        const double w = want[t] < fps ? want[t] : fps, mean = (double)load[t] / frames;
        printf("  %s %.1f..%.1f Hz, a frame %.1f (most %d), longest wait %.0f ms;", (const char*[]){ "every", "world", "far", "hidden" }[t], lo[t], hi[t], mean, most[t], worst_gap[t] * 1e3);
        CHECK(lo[t] > 0.78 * w && hi[t] < (jitter > 0 ? 1.5 : 1.34) * w, "tier %d at %.1f..%.1f Hz, wanted %.1f", t, lo[t], hi[t], w);
        CHECK(t == 0 || worst_gap[t] < 1.46 / w + 2.0 / fps, "tier %d waited %.3f s", t, worst_gap[t]);
        CHECK(most[t] <= mean * (jitter > 0 ? 2.0 : 1.35) + 2.0, "tier %d: %d in one frame, %.1f usual", t, most[t], mean);
        if (t == 1 && fps <= 30.0) CHECK(lo[t] > fps * 0.999, "at %f fps the world is due in every frame", fps);
    }
    printf("\n");
}

/* ---- 1b. the rhythm: the picture plays the way from one update to the next in the time to the one after, so what is seen is the
 * ratio of two intervals that follow each other. A frame rate that wanders, jumps, and has a long frame now and then ---- */
static int due(uint32_t o) { float d; return wc_due(o, &d); }
static void rhythm(const char* name, double (*frame)(double t), double limit, double most_uneven)
{
    enum { N = 180 };
    clear();
    for (int k = 0; k < N; k++) {
        const float d = (22.0f + 14.0f * rnd()) * 100.0f; float a = (rnd() - 0.5f) * 0.8f;
        if (fabsf(a) < 0.12f) a = 0.2f;
        object(OBJ(k), 9, d * cosf(a), d * sinf(a));
    }
    managed(0, N);
    static double last[N], len[N]; static float al[N]; static uint32_t ser[N];
    memset(last, 0, sizeof last); memset(len, 0, sizeof len);
    double t = 0, uneven = 0, wait = 0, rates_lo = 1e9, step_dev = 0; uint64_t n = 0, wild = 0, runs = 0, frames = 0, steps = 0; int peak = 0;
    double mean_sum = 0;
    s_c.late = 0;
    while (t < 60.0) {
        const double dt = frame(t);
        t += dt;
        tick((float)dt, 1, 1, 1); wc_frame();
        int now = 0;
        for (int k = 0; k < N; k++) {
            const int d = due(OBJ(k));
            const float a = wc_alpha(OBJ(k)); const uint32_t sr = wc_serial(OBJ(k));
            if (t > 6.0 && sr == ser[k] && len[k] > 0) { step_dev += fabs((double)(a - al[k]) * len[k] / dt - 1.0); steps++; }
            al[k] = a; ser[k] = sr;
            if (!d) continue;
            now++;
            const double l = t - last[k];
            if (t > 6.0 && len[k] > 0) {
                const double q = l > len[k] ? l / len[k] : len[k] / l;
                uneven += q - 1.0; n++; wild += q > 1.3; if (l > wait) wait = l;
            }
            len[k] = last[k] > 0 ? l : 0; last[k] = t;
        }
        if (t > 6.0) { runs += (uint64_t)now; frames++; if (now > peak) peak = now; mean_sum += dt; }
    }
    const double rate = (double)runs / mean_sum / N;
    (void)rates_lo;
    printf("  %-34s intervals: one to the next %4.1f%% unequal, %4.1f%% of them by a third or more; the picture's speed off by %4.1f%%; %4.1f Hz, longest %3.0f ms, most in a frame %d of %.1f, waited too long %.1f/s\n", name,
           100 * uneven / (double)n, 100.0 * (double)wild / (double)n, 100 * step_dev / (double)steps, rate, wait * 1e3, peak, (double)runs / (double)frames, (double)s_c.late / 60.0);
    if (even()) {
        CHECK(100 * uneven / (double)n < most_uneven, "%s: %.1f%% unequal", name, 100 * uneven / (double)n);
        CHECK(wait < limit, "%s: waited %.3f s", name, wait);
        CHECK(rate > 24 && rate < 41, "%s: %.1f Hz", name, rate);
    }
}
static double f_300(double t) { return 1.0 / (300.0 + 45.0 * sin(t * 1.9) + 60.0 * (rnd() - 0.5)); }
static double f_300h(double t) { static double next; if (t < 0.1) next = 1.0; if (t > next) { next = t + 1.0; return 0.022; } return f_300(t); }
static double f_200(double t) { return 1.0 / (200.0 + 25.0 * sin(t * 0.7) + 40.0 * (rnd() - 0.5)); }
static double f_144(double t) { (void)t; return 1.0 / (144.0 + 14.0 * (rnd() - 0.5)); }
static double f_90(double t) { (void)t; return 1.0 / 90.0; }
static double f_61(double t) { return 1.0 / (61.0 + 5.0 * sin(t) + 3.0 * (rnd() - 0.5)); }
static double f_60(double t) { (void)t; return 1.0 / 60.0; }
static double f_45(double t) { return 1.0 / (45.0 + 6.0 * sin(t * 0.8) + 3.0 * (rnd() - 0.5)); }
static double f_1000(double t) { return 1.0 / (900.0 + 150.0 * sin(t * 1.3) + 200.0 * (rnd() - 0.5)); }
static double f_jump(double t) { return (int)(t / 3.0) & 1 ? 1.0 / 60.0 : 1.0 / 300.0; }
static void rhythms(void)
{
    rhythm("300 fps, wandering", f_300, 0.050, 5);
    rhythm("300 fps, a 22 ms frame a second", f_300h, 0.075, 9);
    rhythm("200 fps, wandering", f_200, 0.050, 6);
    rhythm("144 fps, uneven", f_144, 0.050, 6);
    rhythm("90 fps", f_90, 0.050, 1);
    rhythm("60 fps", f_60, 0.050, 1);
    rhythm("61 fps, wandering", f_61, 0.055, 6);
    rhythm("45 fps, wandering", f_45, 0.060, 12);
    rhythm("900 fps, wandering", f_1000, 0.050, 6);
    rhythm("60 and 300 by turns, 3 s each", f_jump, 0.080, 6);
}

/* ---- 2. changes ---- */
static void run(int frames, float dt, int n) { for (int f = 0; f < frames; f++) { tick(dt, 1, 1, 1); for (int k = 0; k < n; k++) due(OBJ(k)); } }
static void changes(void)
{
    const float D = 1.0f / 240.0f;
    float d;
    clear();
    for (int k = 0; k < 40; k++) object(OBJ(k), 9, -6000.0f - 20.0f * (float)k, 300.0f);
    managed(0, 40);
    run(960, D, 40);
    for (int k = 0; k < 40; k++) CHECK(wc_tier(OBJ(k)) == WC_HIDDEN, "%d", wc_tier(OBJ(k)));
    /* the camera turns: in view, due in that very frame, with the time it waited */
    camera(3.14159f); tick(D, 1, 1, 1);
    int all = 0; for (int k = 0; k < 40; k++) { all += wc_due(OBJ(k), &d); CHECK(d > 0 && d < 0.2f, "%f", d); }
    CHECK(all == 40, "%d of 40 due when they come into view", all);
    CHECK(wc_tier(OBJ(0)) != WC_HIDDEN, "still hidden");
    /* the camera turns there and back every few frames: nobody goes down in between */
    run(480, D, 40);
    int flips = 0, was = wc_tier(OBJ(3));
    for (int f = 0; f < 480; f++) { camera((f / 20) & 1 ? 0 : 3.14159f); tick(D, 1, 1, 1); due(OBJ(3)); const int t = wc_tier(OBJ(3)); flips += t != was; was = t; }
    CHECK(flips <= 1, "tier changed %d times while the camera swung", flips);
    /* an object that walks over the border of near and far, forth and back */
    camera(0); clear(); object(OBJ(0), 9, 4000, 1200); managed(0, 1); run(480, D, 1);
    flips = 0; was = wc_tier(OBJ(0));
    for (int f = 0; f < 2400; f++) { place(OBJ(0), 3830.0f + 150.0f * sinf((float)f * 0.02f), 1200, 0); tick(D, 1, 1, 1); due(OBJ(0)); const int t = wc_tier(OBJ(0)); flips += t != was; was = t; }
    CHECK(flips <= 2, "tier changed %d times at the border", flips);

    /* a scope, 4 times nearer than the aim camera: somebody 90 m away beside the crosshair counts as near while it is up, not before and
     * not after; somebody out of its view, and the aim camera with PS3_FOV at its least, change nothing */
    clear(); object(OBJ(0), 9, 9000, 1500); object(OBJ(1), 9, -9000, 300); managed(0, 2); run(960, D, 2);
    CHECK(wc_tier(OBJ(0)) == WC_FAR, "90 m away without a scope: tier %d", wc_tier(OBJ(0)));
    PF(CAMERA + 0x2AC, 0.1210f); run(480, D, 2); CHECK(wc_tier(OBJ(0)) == WC_FAR, "a narrow aim camera: tier %d", wc_tier(OBJ(0)));
    PF(CAMERA + 0x2AC, 0.0638f); run(2, D, 2);
    CHECK(wc_tier(OBJ(0)) == WC_EVERY_FRAME && wc_tier(OBJ(1)) == WC_HIDDEN, "in the scope: tier %d, behind him: %d", wc_tier(OBJ(0)), wc_tier(OBJ(1)));
    for (int f = 0; f < 60; f++) { tick(D, 1, 1, 1); CHECK(due(OBJ(0)), "in the scope: every frame"); }
    { wc_why_t w; CHECK(wc_explain(OBJ(0), &w) && w.why == WC_WHY_NEAR, "in the scope: reason %d", w.why); }
    camera(0); run(960, D, 2); CHECK(wc_tier(OBJ(0)) == WC_FAR, "the scope is down: tier %d", wc_tier(OBJ(0)));

    /* promoted before anybody asked: this frame; after a no: the answer stays, the next frame */
    clear(); object(OBJ(0), 9, -6000, 300); object(OBJ(1), 9, -6100, 300); managed(0, 2); run(960, D, 2);
    int tries = 0;
    do { tick(D, 1, 1, 1); } while (wc_peek(OBJ(1)) + (wc_due(OBJ(1), &d), 0) && ++tries < 100);
    CHECK(!due(OBJ(1)), "not due expected");
    wc_promote(OBJ(1), 0.5f);
    CHECK(!due(OBJ(1)) && wc_tier(OBJ(1)) == 0, "the answer changed inside the frame");
    { wc_why_t w; wc_explain(OBJ(1), &w); CHECK(w.why == WC_WHY_EVENT && w.by == WC_BY_CALL && w.caller && fabsf(w.left - 0.5f) < 1e-3f, "promoted: reason %d by %d, %f s left", w.why, w.by, w.left); }
    reasons("promoted");
    tick(D, 1, 1, 1); CHECK(due(OBJ(1)), "promoted: due in the next frame");
    due(OBJ(0));
    for (int f = 0; f < 100; f++) { tick(D, 1, 1, 1); if (!(frames_to_turn((uint32_t)find(OBJ(0)), s_every[3]) == 0)) { wc_promote(OBJ(0), 0.2f); break; } due(OBJ(0)); }
    const uint32_t s0 = wc_serial(OBJ(0));
    CHECK(wc_due(OBJ(0), &d) && wc_tier(OBJ(0)) == 0 && d > 0, "promoted before the question: due now");
    CHECK(wc_serial(OBJ(0)) == s0 && wc_alpha(OBJ(0)) == 1.0f, "serial %u -> %u, alpha %f", s0, wc_serial(OBJ(0)), wc_alpha(OBJ(0)));
    for (int f = 0; f < 40; f++) { tick(D, 1, 1, 1); CHECK(due(OBJ(0)), "every frame while promoted"); }
    for (int f = 0; f < 960; f++) { run(1, D, 2); reasons("on the way down"); }
    CHECK(wc_tier(OBJ(0)) == WC_HIDDEN, "back to %d", wc_tier(OBJ(0)));
    PF(OBJ(0) + 0x7F0, 60.0f); run(20, D, 2);
    { wc_why_t w; wc_explain(OBJ(0), &w); CHECK(w.why == WC_WHY_EVENT && w.by == WC_BY_HEALTH, "hurt: reason %d by %d", w.why, w.by); }
    run(1200, D, 2);

    /* a cutscene: everything in every frame, with exactly the frame's length */
    s_play = 0; tick(D, 1, 1, 1); due(OBJ(0)); reasons("cutscene"); CHECK(why(OBJ(0)) == WC_WHY_SCENE, "cutscene: reason %d", why(OBJ(0)));
    for (int f = 0; f < 5; f++) { CHECK(wc_due(OBJ(0), &d) && wc_tier(OBJ(0)) == 0, "cutscene"); if (f) CHECK(d == D, "%f", d); tick(D, 1, 1, 1); }
    s_play = 1;

    /* the kinds */
    clear();
    object(OBJ(0), 11, -9000, 0); object(OBJ(1), 55, -9000, 0); object(OBJ(2), 300, -9000, 0); object(OBJ(3), 9, -9000, 0); P32(OBJ(3) + 0x12B0, 4);
    object(OBJ(4), 9, -9000, 0); object(OBJ(5), 9, -9000, 0); P32(OBJ(5) + 0x12AC, 0x111); object(OBJ(6), 68, -9000, 0); object(OBJ(7), 68, -9000, 100);
    object(OBJ(8), 90, -9000, 0); object(OBJ(9), 40, -9000, 0); object(OBJ(10), 9, -3000, 0); P32(OBJ(10) + 0x12AC, 0x111);
    memset(vm_base + OBJ(11), 0, 0x2000); P32(OBJ(11), 0xDEADBEEF);
    managed(3, 1); P32(PEDS + 0x1020, OBJ(3)); P32(0x009A66CC, TRAFFIC + 0x1000); P32(TRAFFIC + 0x1000, TRAFFIC); P32(TRAFFIC + 0x1E0, TRAFFIC + 0x800); P32(TRAFFIC + 0x1D4, 1); P32(TRAFFIC + 0x800, OBJ(7));
    run(960, D, 12);
    const int want[12] = { 0, 0, 0, 0, 1, 1, 1, 3, 3, 1, 0, 0 };
    for (int k = 0; k < 12; k++) CHECK(wc_tier(OBJ(k)) == want[k], "kind %d: tier %d, not %d", k, wc_tier(OBJ(k)), want[k]);
    reasons("kinds");
    CHECK(why(OBJ(3)) == WC_WHY_STORY, "a story character: reason %d", why(OBJ(3)));
    for (int k = 4; k < 7; k++) CHECK(why(OBJ(k)) == WC_WHY_KEPT_WORLD, "kind %d is not the managers': reason %d", k, why(OBJ(k)));
    CHECK(why(OBJ(7)) == WC_WHY_OUT_OF_VIEW && why(OBJ(10)) == WC_WHY_FIGHT, "reasons %d %d", why(OBJ(7)), why(OBJ(10)));
    CHECK(why(OBJ(11)) == WC_WHY_NOT_ON_IT && why(OBJ(0)) == WC_WHY_NOT_ON_IT && why(0x00F80000u) == WC_WHY_NOT_ON_IT, "not on the clock");
    P32(OBJ(5) + 0x1E18, OBJ(6)); run(20, D, 12); CHECK(wc_tier(OBJ(5)) == 0, "a fighter with a target");
    /* wc_steady: not below 30 Hz while it lasts, never above what the clock gives; what is held is what wc_objects names */
    CHECK(wc_tier(OBJ(7)) == 3, "traffic behind the camera: %d", wc_tier(OBJ(7)));
    for (int f = 0; f < 120; f++) { wc_steady(OBJ(7), 0.25f); wc_steady(OBJ(1), 0.25f); tick(D, 1, 1, 1); for (int k = 0; k < 12; k++) due(OBJ(k)); }
    CHECK(wc_tier(OBJ(7)) == 1 && wc_tier(OBJ(1)) == 0, "steady: %d %d", wc_tier(OBJ(7)), wc_tier(OBJ(1)));
    { uint32_t keys[64]; const uint32_t all = wc_objects(keys, 64, 0), held = wc_objects(keys, 64, 1); int ok = held > 0 && held < all;
      for (uint32_t k = 0; k < held; k++) ok &= wc_tier(keys[k]) != 0; CHECK(ok && wc_objects(keys, 1, 0) == 1, "wc_objects: %u of %u", held, all); }
    run(960, D, 12); CHECK(wc_tier(OBJ(7)) == 3, "steady is over");
    /* the traffic's car stands on springs: its tier says out of view, its updates come at the world's rate, their steps add up */
    for (int k = 0; k < 6; k++) {
        static const float fps[6] = { 30, 45, 60, 120, 300, 500 };
        const float f = 1.0f / fps[k];
        run((int)(3 * fps[k]), f, 12);
        int n = 0; float longest = 0, sum = 0;
        for (int j = 0; j < (int)(4 * fps[k]); j++) { tick(f, 1, 1, 1); float dt; const int on = wc_due(OBJ(7), &dt); for (int m = 0; m < 12; m++) due(OBJ(m)); if (on) { n++; sum += dt; if (dt > longest) longest = dt; } }
        wc_why_t w; wc_explain(OBJ(7), &w);
        CHECK(wc_tier(OBJ(7)) == 3 && w.tier == 3, "at %.0f fps the car's tier is %d", fps[k], wc_tier(OBJ(7)));
        if (s_cars_30) CHECK(n >= 4 * 22 && longest < 0.067f && w.every * f < 0.05f, "a hidden car at %.0f fps: %d updates in 4 s, the longest step %.4f, every %u", fps[k], n, longest, w.every);
        else CHECK(n < 4 * 11 && longest > 0.1f, "PS3_PC_WORLDCLOCK_CARS=0 at %.0f fps: %d updates in 4 s, the longest step %.4f", fps[k], n, longest);
        CHECK(sum > 3.8f && sum < 4.2f, "its steps add up to %.3f s of 4", sum);
    }
    run(960, D, 12);
    /* what Cole rides, what hangs on something */
    vm_base[COLE + 0x64] = 1; P32(COLE + 0x1C, OBJ(7)); run(2, D, 12); CHECK(wc_tier(OBJ(7)) == 0, "ridden"); vm_base[COLE + 0x64] = 0;
    vm_base[OBJ(8) + 0x64] = 1; P32(OBJ(8) + 0x1C, OBJ(7)); run(960, D, 12);
    int same = 0, held = 0;
    for (int f = 0; f < 480; f++) { tick(D, 1, 1, 1); const int a = due(OBJ(8)), b = due(OBJ(7)); same += a == b; held += !a; }
    CHECK(same == 480 && held > 400, "child and parent together in %d of 480 frames, held in %d", same, held);
    P32(OBJ(8) + 0x1C, COLE); run(40, D, 12); CHECK(wc_tier(OBJ(8)) == 0, "carried by Cole");
    /* hurt: seen by its health */
    clear(); object(OBJ(0), 9, -9000, 0); managed(0, 1); run(960, D, 1); CHECK(wc_tier(OBJ(0)) == 3, "hidden");
    PF(OBJ(0) + 0x7F0, 50); run(40, D, 1); CHECK(wc_tier(OBJ(0)) == 0, "hurt");
    run(1200, D, 1); CHECK(wc_tier(OBJ(0)) == 3, "well again");
    /* put somewhere else, no number */
    place(OBJ(0), -9000, 90000, 0); run(40, D, 1); CHECK(wc_tier(OBJ(0)) == 0, "somewhere else");
    place(OBJ(0), NAN, 0, 0); run(960, D, 1); CHECK(wc_tier(OBJ(0)) == 0, "no place"); CHECK(wc_due(OBJ(0), &d) && d == D, "%f", d);
    /* the event bus */
    clear(); object(OBJ(0), 9, -9000, 0); managed(0, 1); run(960, D, 1);
    static ppu_context c; memset(&c, 0, sizeof c); c.thread_id = 1; c.gpr[4] = 11; c.gpr[5] = 0x00F50000;
    P32(0x00F50000, 0x00F50010); P32(0x00F50004, 2); P32(0x00F50010, 0); P32(0x00F50014, OBJ(0)); P32(0x00F50018, 4); P32(0x00F5001C, 7);
    const int b0 = s_bodies; s_hook(&c, NULL); CHECK(s_bodies == b0 + 1, "the game's own function"); run(1, D, 1); CHECK(wc_tier(OBJ(0)) == 0, "a hit by the event bus");
    /* no camera: every frame */
    run(1200, D, 1); CHECK(wc_tier(OBJ(0)) == 3, "hidden"); P32(CAMERA_AT, 0); run(1, D, 1); CHECK(wc_tier(OBJ(0)) == 0, "no camera"); P32(CAMERA_AT, CAMERA);
}

/* ---- 3. time that is no time ---- */
static void times(void)
{
    const float D = 1.0f / 120.0f;
    float d; double sum = 0;
    clear(); object(OBJ(0), 9, -9000, 0); object(OBJ(1), 200, 0, 0); managed(0, 1); run(600, D, 1);
    while (!due(OBJ(0))) tick(D, 1, 1, 1);
    const double t0 = s_world_t;
    double upto = t0;
#define STEP(real, s0) do { tick(real, s0, 1, 1); if (wc_due(OBJ(0), &d)) { sum += d; upto = s_world_t; } CHECK(d >= 0 && d <= 0.25f, "%f", d); } while (0)
    for (int f = 0; f < 5; f++) STEP(D, 1);
    const double before = sum;
    for (int f = 0; f < 200; f++) { tick(D, 0, 0, 1); CHECK(wc_due(OBJ(0), &d) && d == 0, "paused: %f", d); }      /* a pause */
    CHECK(sum == before, "time in a pause");
    for (int f = 0; f < 40; f++) STEP(D, 1);
    for (int f = 0; f < 60; f++) STEP(D, 0.2f);                                                     /* slow motion */
    STEP(1.0f / 15.0f, 1); for (int f = 0; f < 60; f++) STEP(D, 1);                                 /* a hitch */
    CHECK(fabs(sum - (upto - t0)) < 1e-4, "steps %.6f of %.6f s", sum, upto - t0);
    /* the stamp moved back at the frame's end (PS3_GCLOCK_CARRY): the same frame */
    tick(D, 1, 1, 1); const int a = due(OBJ(0)); const uint32_t fr = s_frame;
    const uint64_t back = s_tb - 400000; P32(CLOCK + 0xE0, (uint32_t)(back >> 32)); P32(CLOCK + 0xE4, (uint32_t)back);
    CHECK(due(OBJ(0)) == a && s_frame == fr, "a new frame from the carry");
    wc_frame(); wc_frame(); CHECK(s_frame == fr, "wc_frame twice"); tick(D, 1, 1, 1); wc_frame(); wc_frame(); CHECK(s_frame == fr + 1, "one frame, %u", s_frame - fr);
    /* lengths that are none */
    const uint32_t bad[] = { 0x7FC00000u, 0xFFFFFFFFu, 0x7F800000u, 0xBF800000u, 0x501502F9u };
    for (int k = 0; k < 5; k++) { tick(D, 1, 1, 1); P32(CLOCK + 8, bad[k]); CHECK(wc_due(OBJ(0), &d) && d == 0, "%f", d); }
    run(100, D, 1);
    /* not asked for a while: that time was not its own */
    for (int f = 0; f < 200; f++) { tick(D, 1, 1, 1); wc_tier(OBJ(0)); }
    CHECK(wc_due(OBJ(0), &d) && d <= D * 1.01f, "after a gap: %f", d);
    /* unknown: the frame's own number */
    CHECK(wc_due(OBJ(1), &d) && d == D && wc_serial(OBJ(1)) == 0 && wc_alpha(OBJ(1)) == 1.0f, "unknown");
    CHECK(wc_due(0, &d) && wc_due(3, &d) && wc_due(0xFFFFFFFFu, &d) && wc_due(OBJ(0), NULL) >= 0, "no object");
}

/* ---- 4. an object's own time ---- */
static uint32_t live(int k) { return R32(kLength[k]); }
static void own_time(void)
{
    const float D = 1.0f / 120.0f;
    clear();
    for (int f = 0; f < 300; f++) { tick(D, 1, 1, 1); wc_frame(); }
    for (int f = 0; f < 4; f++) { tick(D, 0.25f, 1, 0.5f); wc_frame(); }        /* slow motion began 4 frames ago */
    uint32_t was[64]; for (uint32_t k = 0; k < 64; k++) was[k] = R32(CLOCK + 4 * k);
    CHECK(!wc_active(), "active");
    wc_enter(8.0f * D * 0.25f + 0.0f);                  /* = 2 ticks of full speed: 4 slow frames (1 tick) and 1 full one before */
    CHECK(wc_active() && RF(CLOCK + 8) == 2.0f * D, "%f", RF(CLOCK + 8));
    CHECK(fabsf(RF(CLOCK + 0x18) - 5.0f * D) < 1e-5f, "cameras %f", RF(CLOCK + 0x18) / D);
    CHECK(fabsf(RF(CLOCK + 0x28) - 3.0f * D) < 1e-5f, "layers %f", RF(CLOCK + 0x28) / D);
    CHECK(RF(CLOCK + 8) != RF(CLOCK) * RF(CLOCK + 0x10), "C1a's test: an own time is on");
    for (uint32_t k = 0; k < 64; k++) if (k != 2 && k != 6 && k != 10) CHECK(R32(CLOCK + 4 * k) == was[k], "+0x%X changed", 4 * k);
    /* inside it: a scale may change, another own time, 12 deep */
    PF(CLOCK + 0x10, 0.5f); was[4] = asu(0.5f);
    uint32_t seen[12][3];
    for (int k = 0; k < 11; k++) { for (int j = 0; j < 3; j++) seen[k][j] = live(j); wc_enter(D * (float)(k + 3)); }
    for (int k = 10; k >= 0; k--) { wc_leave(); for (int j = 0; j < 3; j++) CHECK(live(j) == seen[k][j], "level %d clock %d", k, j); }
    /* the frame's own length inside another's */
    wc_enter(RF(CLOCK) * 0.25f); CHECK(live(0) == was[2] && live(1) == was[6] && live(2) == was[10], "the frame's own"); wc_leave();
    wc_leave();
    for (uint32_t k = 0; k < 64; k++) CHECK(R32(CLOCK + 4 * k) == was[k], "+0x%X not put back", 4 * k);
    wc_leave(); CHECK(!wc_active() && s_depth == 0, "one leave too many");
    const float odd[] = { NAN, INFINITY, -INFINITY, -1.0f, 0.0f, 1e30f, 1e-30f };
    for (int k = 0; k < 7; k++) {
        wc_enter(odd[k]);
        for (int j = 0; j < 3; j++) CHECK(asf(live(j)) > 0 && asf(live(j)) <= 0.5f, "enter(%g): clock %d %g", odd[k], j, asf(live(j)));
        wc_leave();
    }
    for (uint32_t k = 0; k < 64; k++) CHECK(R32(CLOCK + 4 * k) == was[k], "+0x%X not put back", 4 * k);
    /* the game wrote a length meanwhile: its value stays */
    wc_enter(0.02f); PF(CLOCK + 8, 0.03f); wc_leave(); CHECK(RF(CLOCK + 8) == 0.03f && live(1) == was[6], "the game's own write");
    /* a missing leave ends with the frame */
    wc_enter(0.02f); tick(D, 1, 1, 1); wc_frame(); CHECK(!wc_active() && RF(CLOCK + 8) == D, "a new frame");
    /* longer ago than is kept */
    for (int f = 0; f < 600; f++) { tick(0.0004f, 1, 1, 2); wc_frame(); }
    wc_enter(0.2f); CHECK(fabsf(RF(CLOCK + 0x18) - 0.2f) < 1e-3f && fabsf(RF(CLOCK + 0x28) - 0.4f) < 1e-3f, "%f %f", RF(CLOCK + 0x18), RF(CLOCK + 0x28)); wc_leave();
}

/* ---- 5. addresses used again; the table ---- */
static void addresses(void)
{
    const float D = 1.0f / 240.0f; float d;
    clear(); object(OBJ(0), 9, -9000, 0); managed(0, 1); run(960, D, 1);
    const uint32_t s = wc_serial(OBJ(0)); CHECK(s > 20 && wc_tier(OBJ(0)) == 3, "serial %u", s);
    object(OBJ(0), 90, -9000, 0); tick(D, 1, 1, 1);     /* another kind lives there now */
    CHECK(wc_due(OBJ(0), &d) && d == D && wc_tier(OBJ(0)) == 0 && wc_serial(OBJ(0)) > s, "new at an old address: %f", d);
    object(OBJ(0), 55, -9000, 0); run(960, D, 1); CHECK(wc_tier(OBJ(0)) == 0 && wc_due(OBJ(0), &d) && d == D, "a shot at an old address");
    clear(); object(OBJ(0), 9, -9000, 0); managed(0, 1); run(960, D, 1); wc_forget(OBJ(0)); CHECK(find(OBJ(0)) < 0, "forgotten"); tick(D, 1, 1, 1);
    CHECK(wc_due(OBJ(0), &d) && d == D && wc_tier(OBJ(0)) == 0, "as new"); wc_forget(OBJ(5));
    for (int f = 0; f < 700; f++) { tick(D, 1, 1, 1); wc_frame(); } CHECK(s_n == 0, "nobody asks: %u rows", s_n);
    /* many come and go */
    static uint8_t in[12000]; int n = 0;
    clear(); memset(in, 0, sizeof in);
    for (int k = 0; k < 12000; k++) P32(0x01000000u + 0x400u * (uint32_t)k, vt_of(90));
    tick(D, 1, 1, 1);
    for (int k = 0; k < 400000; k++) {
        const int o = (int)(rnd() * 12000.0f) % 12000; const uint32_t key = 0x01000000u + 0x400u * (uint32_t)o;
        if (rnd() < 0.5f) { const int full = s_n >= CAP; wc_due(key, &d); if (!in[o] && !full) { in[o] = 1; n++; } }
        else { wc_forget(key); if (in[o]) { in[o] = 0; n--; } }
        if (k % 1000 == 0) { CHECK((int)s_n == n, "%u rows, %d", s_n, n); for (int j = 0; j < 12000; j += 7) CHECK((find(0x01000000u + 0x400u * (uint32_t)j) >= 0) == in[j], "row of %d", j); }
    }
    for (int k = 0; k < 12000; k++) wc_due(0x01000000u + 0x400u * (uint32_t)k, &d);
    CHECK(s_n == CAP, "full: %u", s_n); CHECK(wc_due(0x01000000u + 0x400u * 11999u, &d) && d == D, "no room: every frame");
    for (int f = 0; f < 20; f++) { tick(D, 1, 1, 1); wc_frame(); }
}

/* ---- 6. trees: a member stands where its lead stands, with a serial of its own that never goes back ---- */
static int64_t s_back;
static void trees(void)
{
    enum { N = 200, LEADS = 40 };                       /* 0..39 lead, 40..199 hang on one of them or on nothing; 30..39 are Cole-like: not on the clock */
    static uint32_t serial[N], lead[N], seen[N];
    float d;
    clear(); memset(lead, 0, sizeof lead); memset(serial, 0, sizeof serial); memset(seen, 0, sizeof seen);
    for (int k = 0; k < N; k++) {
        object(OBJ(k), k < LEADS ? (k < 30 ? 9 : 11) : 90, 0, 0);
        const float r = 100.0f * (3.0f + 90.0f * rnd()), a = 6.2831f * rnd();
        place(OBJ(k), r * cosf(a), r * sinf(a), 0);
    }
    managed(0, 30);
    tick(0.01f, 1, 1, 1); CHECK(wc_serial(0x01FF0000u) == 0 && wc_alpha(0x01FF0000u) == 1.0f, "nobody knows it");
    int moves = 0, went = 0;
    for (int f = 0; f < 30000; f++) {
        tick(0.007f, 1, 1, 1); wc_frame();
        for (int n = f % 3000 < 2000 ? (int)(rnd() * 3.0f) : 0; n; n--) {
            const int k = LEADS + (int)(rnd() * (N - LEADS)), to = (int)(rnd() * 1.2f * LEADS);
            lead[k] = to < LEADS ? OBJ(to) : 0; wc_lead(OBJ(k), lead[k]); moves++;
        }
        if (f % 700 == 699) {                           /* a lead dies, another lives there; its members are told again */
            const int k = (int)(rnd() * 30.0f);
            wc_forget(OBJ(k)); object(OBJ(k), 9, 9000.0f * (rnd() - 0.5f), 9000.0f * (rnd() - 0.5f)); serial[k] = 0;
        }
        if (f % 2500 == 2499) { const int k = LEADS + (int)(rnd() * (N - LEADS)); wc_forget(OBJ(k)); lead[k] = 0; serial[k] = 0; seen[k] = 0; }
        if (rnd() < 0.02f) { const int k = LEADS + (int)(rnd() * (N - LEADS)); if (lead[k]) { wc_promote(OBJ(k), 0.1f); CHECK(wc_tier(lead[k]) == 0, "its lead is promoted"); } }
        for (int k = 0; k < N; k++) {
            const uint32_t o = OBJ(k), l = lead[k];
            if (l) {
                float e;
                const int p = wc_peek(l);
                CHECK(wc_peek(o) == p, "peek"); CHECK(wc_tier(o) == wc_tier(l), "tier %d, lead %d", wc_tier(o), wc_tier(l));
                if (k % 7 == 0) CHECK(wc_due(o, &d) == wc_due(l, &e) && asu(d) == asu(e), "due");
            } else if (k % 3 || wc_tier(o) == 0) wc_due(o, &d);
        }
        for (int k = 0; k < N; k++) {
            const uint32_t o = OBJ(k), l = lead[k], s = wc_serial(o);
            if (l && s) { CHECK(asu(wc_alpha(o)) == asu(wc_alpha(l)), "alpha %f, lead %f", wc_alpha(o), wc_alpha(l)); }
            if (l && !wc_serial(l)) CHECK(!s && wc_alpha(o) == 1.0f, "its lead is not on the clock, serial %u", s);
            if (s) { if ((int32_t)(s - serial[k]) < 0) { s_back++; CHECK(0, "serial of %d back: %u -> %u", k, serial[k], s); } went += s != serial[k]; serial[k] = s; }
        }
        /* nothing moves: a member's serial goes up exactly when its lead's does */
        static uint32_t before[N];
        if (f % 3000 > 2002) for (int k = LEADS; k < N; k++) if (lead[k] && before[k]) {
            const int li = (int)((lead[k] - OBJ(0)) / 0x2000u);
            if (before[li] && f % 700 > 2 && f % 700 < 699 && f % 2500 > 2 && f % 2500 < 2499) CHECK((serial[k] != before[k]) == (serial[li] != before[li]), "member %d: %u -> %u, its lead %u -> %u", k, before[k], serial[k], before[li], serial[li]);
        }
        memcpy(before, serial, sizeof before);
    }
    printf("trees: %d moves, %d new states, %lld serials that went back\n", moves, went, (long long)s_back);
    /* told no by wc_turn: a promotion later in the frame does not change it, for the lead or a member; the next frame it does */
    int told = 0;
    for (int f = 0; f < 4000; f++) {
        tick(0.007f, 1, 1, 1); wc_frame();
        for (int k = 0; k < N; k++) if (!lead[k]) {
            const int yes = wc_turn(OBJ(k)); int member = -1;
            for (int m = LEADS; m < N && member < 0; m++) if (lead[m] == OBJ(k)) member = m;
            if (!yes && rnd() < 0.05f) { wc_promote(OBJ(member >= 0 ? member : k), 0.1f); told++; CHECK(!wc_due(OBJ(k), &d) && !wc_peek(OBJ(k)), "told no, then yes"); if (member >= 0) CHECK(!wc_due(OBJ(member), &d), "its member hears yes"); lead[k] = 1; }
            else if (yes) wc_due(OBJ(k), &d);
        }
        tick(0.007f, 1, 1, 1); wc_frame();
        for (int k = 0; k < N; k++) { if (lead[k] == 1) { CHECK(wc_turn(OBJ(k)) && wc_due(OBJ(k), &d), "promoted: the next frame"); lead[k] = 0; } else if (!lead[k] && wc_turn(OBJ(k))) wc_due(OBJ(k), &d); }
    }
    CHECK(told > 100, "%d told no", told);
    /* full: whoever finds no room stays by itself */
    for (int k = 0; k < 9000; k++) wc_lead(0x01000000u + 0x400u * (uint32_t)k, 0x01000000u + 0x400u * 11000u);
    CHECK(g_live == (int)CAP, "%d entries", g_live);
    for (int k = 0; k < 9000; k++) wc_forget(0x01000000u + 0x400u * (uint32_t)k);
    clear();
}

/* ---- 7. who is not blended stays at every frame ---- */
static void blending(void)
{
    enum { N = 60 };                                    /* k % 6: 0 a skin, 1 rigid joints, 2 one piece, 3 joints but not drawn yet, 4 one piece that holds a skin, 5 the skin it holds */
    float d;
    clear();
    for (int k = 0; k < N; k++) {
        const int g = k % 6;
        object(OBJ(k), 9, 6000.0f + 20.0f * (float)k, 2500);
        model(OBJ(k), g == 2 || g == 4 ? 1 : 24, g != 3, g == 0 || g == 5);
    }
    managed(0, N);
    for (int k = 5; k < N; k += 6) wc_lead(OBJ(k), OBJ(k - 1));
#define FRAMES(n) for (int f = 0; f < (n); f++) { tick(0.007f, 1, 1, 1); wc_frame(); for (int k = 0; k < N; k++) if (k % 6 != 5) wc_due(OBJ(k), &d); }
#define SKIN(k) ((k) % 6 == 0 || (k) % 6 >= 3)
    FRAMES(600) for (int k = 0; k < N; k++) CHECK(wc_tier(OBJ(k)) > 0, "all are blended: %d", k);
    s_skins = 0; FRAMES(1) for (int k = 0; k < N; k++) CHECK(SKIN(k) ? wc_tier(OBJ(k)) == 0 && (k % 6 == 5 || wc_due(OBJ(k), &d)) : wc_tier(OBJ(k)) > 0, "no skins, the next frame: %d has %d", k, wc_tier(OBJ(k)));
    FRAMES(600) for (int k = 0; k < N; k++) CHECK(SKIN(k) ? wc_tier(OBJ(k)) == 0 && wc_alpha(OBJ(k)) == 1.0f : wc_tier(OBJ(k)) > 0, "no skins: %d has %d", k, wc_tier(OBJ(k)));
    reasons("no skins"); CHECK(why(OBJ(0)) == WC_WHY_NO_SKIN_BLEND, "no skins: reason %d", why(OBJ(0)));
    wc_lead(OBJ(5), OBJ(2)); FRAMES(1) CHECK(wc_tier(OBJ(2)) == 0 && wc_tier(OBJ(5)) == 0, "it holds a skin now"); FRAMES(300) CHECK(wc_tier(OBJ(4)) > 0, "it holds none any more");
    model(OBJ(3), 24, 1, 0); FRAMES(300) CHECK(wc_tier(OBJ(3)) > 0, "drawn at last, without a skin");
    s_skins = 1; FRAMES(600) for (int k = 0; k < N; k++) CHECK(wc_tier(OBJ(k)) > 0, "blended again: %d", k);
    s_rigid = 0; FRAMES(1) for (int k = 0; k < N; k++) CHECK(wc_tier(OBJ(k)) == 0, "nothing is blended: %d", k);
    FRAMES(300) for (int k = 0; k < N; k++) CHECK(wc_tier(OBJ(k)) == 0 && wc_due(k % 6 == 5 ? OBJ(k - 1) : OBJ(k), &d), "nothing is blended: %d", k);
    s_rigid = 1; FRAMES(600) for (int k = 0; k < N; k++) CHECK(wc_tier(OBJ(k)) > 0, "blended again: %d", k);
    wc_blending(NULL, NULL); FRAMES(1) for (int k = 0; k < N; k++) CHECK(wc_tier(OBJ(k)) == 0, "nobody said that he blends: %d", k);
    wc_blending(rigid_on, skins_on);
    clear();
}

/* ---- 8. another thread reads while frames go by ---- */
static volatile int s_stop; static uint64_t s_reads, s_wrong, s_known;
static void* reader(void* a)
{
    (void)a; static uint32_t last[64];
    while (!s_stop) for (int k = 0; k < 64; k++) {
        const uint32_t s = wc_serial(OBJ(k)); const float al = wc_alpha(OBJ(k)); const int t = wc_tier(OBJ(k));
        if (!(al >= 0 && al <= 1) || t < 0 || t > 3 || (s && (int32_t)(s - last[k]) < 0)) s_wrong++;
        if (s) { last[k] = s; s_known++; }
        s_reads++;
    }
    return NULL;
}
static void threads(void)
{
    clear(); for (int k = 0; k < 64; k++) object(OBJ(k), 9, 2500.0f + 60.0f * (float)k, 900); managed(0, 64); run(500, 0.004f, 64);
    for (int k = 32; k < 64; k++) wc_lead(OBJ(k), OBJ(k - 32));
    pthread_t t; pthread_create(&t, NULL, reader, NULL);
    for (int f = 0; f < 400; f++) { run(100, 0.004f, 64); const int k = 32 + (int)(rnd() * 32.0f); wc_lead(OBJ(k), rnd() < 0.2f ? 0 : OBJ((int)(rnd() * 32.0f))); }
    s_stop = 1; pthread_join(t, NULL);
    printf("another thread: %llu reads, %llu of objects on the clock, %llu wrong\n", (unsigned long long)s_reads, (unsigned long long)s_known, (unsigned long long)s_wrong);
    CHECK(!s_wrong && s_known > 1000, "reads from another thread");
}

int main(void)
{
    vm_base = calloc(1, 0x02000000);
    memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    for (int id = 5; id <= 300; id++) if (id == 9 || id == 11 || id == 40 || id == 55 || id == 68 || id == 90 || id == 200 || id == 300) class_make(id);
    P32(COLE_AT, COLE); P32(CAMERA_AT, CAMERA); camera(0);
    s_said = 1e18;                                      /* no 30 s lines */
    { const char* e = getenv("PS3_PC_WORLDCLOCK_CARS"); s_cars_30 = !(e && e[0] == '0'); }
    inf2_worldclock_install();
    wc_blending(rigid_on, skins_on);
    if (!wc_on()) {
        float d; object(OBJ(0), 9, -9000, 0); managed(0, 1);
        for (int f = 0; f < 500; f++) { tick(0.004f, 1, 1, 1); wc_frame(); CHECK(wc_due(OBJ(0), &d) && d == 0.004f && !wc_tier(OBJ(0)) && wc_alpha(OBJ(0)) == 1.0f && !wc_serial(OBJ(0)), "off"); }
        wc_enter(0.02f); CHECK(RF(CLOCK + 8) == 0.02f && fabsf(RF(CLOCK + 0x18) - 0.02f) < 1e-6f, "an own time works with the clock off"); wc_leave(); CHECK(RF(CLOCK + 8) == 0.004f, "back");
        printf("%s (clock off)\n", s_fails ? "FAILED" : "ok");
        return s_fails != 0;
    }
    rates(30, 0); rates(60, 0); rates(144, 0); rates(240, 0);
    rates(20, 0); rates(50, 0); rates(90, 0); rates(120, 0); rates(500, 0); rates(60, 0.6f); rates(144, 0.6f);
    rhythms();
    changes(); times(); own_time(); addresses(); trees(); blending(); threads();
    s_said = s_t[REAL] - 31.0; run(3, 0.004f, 64);      /* the line */
    printf("reasons asked %llu times; how often each:", (unsigned long long)s_asked_why); for (int k = 0; k <= WC_WHY_OUT_OF_VIEW; k++) printf(" %llu", (unsigned long long)s_why_seen[k]); printf("\n");
    printf("%s (%d failed checks)\n", s_fails ? "FAILED" : "ok", s_fails);
    return s_fails != 0;
}
