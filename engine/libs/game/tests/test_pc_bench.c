/* test_pc_bench.c -- the benchmark's logic without the game: the camera's path, the tour's order, refusals, what goes back at the
 * end, the clock, the numbers, the files.
 *   clang -std=gnu17 -O1 engine/libs/game/tests/test_pc_bench.c -o t && ./t                         (work/merge_check.sh runs it) */
#define PC_BENCH_HOST_TEST 1
#include <stdint.h>
#include <stdio.h>
static uint32_t g_mem_a = 0x3D888889u, g_mem_b = 0x3D088889u, g_last_hi = 5, g_last_lo = 6;
static uint32_t* mem(uint32_t ea) { return ea == 0x009A0AD4u ? &g_mem_a : ea == 0x009A0ADCu ? &g_mem_b : ea == 0x00A2C5E0u ? &g_last_hi : &g_last_lo; }
static uint32_t R32(uint32_t ea) { return *mem(ea); }
static void W32(uint32_t ea, uint32_t v) { *mem(ea) = v; }
static volatile unsigned long long g_ps3_pace_wait_us;
static uint64_t g_own;
static uint64_t inf2_rthread_main_wait_ns(void) { return g_own; }
static double inf2_frame_target_ms(void) { return 1000.0 / 60.0; }
#include "../pc_bench.c"

/* pc_stats for the test: one count, one level */
static uint64_t g_draws, g_awake, g_tex, g_pose;
int pc_stats_find(const char* g, const char* n)
{ return !strcmp(n, "draw calls") ? 0 : !strcmp(n, "bodies awake") ? 1 : !strcmp(n, "texture bytes sent") ? 2 : !strcmp(n, "pose bytes sent") ? 3 : g ? -1 : -2; }
int pc_stats_get(int i, struct pc_stat_view* v)
{ memset(v, 0, sizeof *v); v->kind = i == 1 ? PC_STAT_LEVEL : PC_STAT_COUNT; v->total = i == 0 ? g_draws : i == 1 ? g_awake : i == 2 ? g_tex : g_pose; return 1; }

static int pass, fail;
#define OK(c) do { if (c) pass++; else { fail++; printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)
static float dist(const float a[3], const float b[3]) { return sqrtf((a[0]-b[0])*(a[0]-b[0]) + (a[1]-b[1])*(a[1]-b[1]) + (a[2]-b[2])*(a[2]-b[2])); }

static pc_bench_in good(void) { pc_bench_in in; memset(&in, 0, sizeof in); in.gameplay = in.camera_ok = 1; in.dt = 1.0f / 60.0f; return in; }

int main(void)
{
    /* the path: through every point, no jumps, never NaN, never far from its points */
    for (int i = 0; i < PCB_STATIONS; i++) {
        const pcb_station* s = pc_bench_tour(i);
        OK(station_wrong(s) == NULL);
        OK(fabsf(s->key[s->nkeys - 1].t - s->length) < 0.01f && s->key[0].t == 0.0f);
        float e[3], a[3], pe[3], pa[3];
        for (int k = 0; k < s->nkeys; k++) { pc_bench_path(s, s->key[k].t, e, a); OK(dist(e, s->key[k].eye) < 1.0f); if (s->ahead <= 0.0f) OK(dist(a, s->key[k].at) < 1.0f); }
        float turn = 0.0f, step = 0.0f;
        pc_bench_path(s, 0.0f, pe, pa);
        for (float t = STEP; t < s->length; t += STEP) {
            pc_bench_path(s, t, e, a);
            for (int c = 0; c < 3; c++) if (!isfinite(e[c]) || !isfinite(a[c]) || fabsf(e[c]) > 1e5f) { fail++; printf("station %d t %g\n", i, t); }
            float d0[3], d1[3]; const float l0 = dist(pa, pe), l1 = dist(a, e);
            for (int c = 0; c < 3; c++) { d0[c] = (pa[c] - pe[c]) / l0; d1[c] = (a[c] - e[c]) / l1; }
            const float w = dist(d0, d1);
            if (w > turn) turn = w;
            if (dist(e, pe) > step) step = dist(e, pe);
            memcpy(pe, e, 12); memcpy(pa, a, 12);
        }
        printf("  %-22s fastest %5.0f units/s, turns at most %4.1f degrees/s\n", s->name, step * 60.0f, turn * 60.0f * 57.3f);
        OK(turn * 60.0f * 57.3f < 75.0f);
        OK(step * 60.0f < 6000.0f);
        pc_bench_path(s, NAN, e, a); OK(isfinite(e[0]) && isfinite(a[0]));
        pc_bench_path(s, 1e9f, e, a); OK(isfinite(e[0]) && isfinite(a[0]) && dist(e, a) > 1.0f);
    }

    /* the tour as a file: the same back, wrong ones refused and nothing changed */
    static char txt[16384], bad[16384];
    const uint32_t id = pc_bench_tour_id();
    const char* why = NULL;
    OK(pc_bench_tour_text(txt, sizeof txt) > 500);
    OK(pc_bench_tour_text(bad, 100) == 0 && bad[0] == 0);
    OK(pc_bench_tour_parse(txt, &why) == 1 && !why && pc_bench_tour_id() == id);
    snprintf(bad, sizeof bad, "%s", txt); memcpy(strstr(bad, "settle = 3"), "settle = n", 10);
    OK(!pc_bench_tour_parse(bad, &why) && why && pc_bench_tour_id() == id);
    OK(!pc_bench_tour_parse("", &why) && !pc_bench_tour_parse("[a]\ncam = nan 1 2 3 4 5 6\n", &why) && pc_bench_tour_id() == id);
    snprintf(bad, sizeof bad, "%s", txt); memcpy(strstr(bad, "cole = -51253.0"), "cole = -91253.0", 15);
    OK(pc_bench_tour_parse(bad, &why) == 1 && pc_bench_tour_id() != id);
    OK(pc_bench_tour_parse(txt, &why) == 1 && pc_bench_tour_id() == id);

    /* a tour of pictures may have up to 24 stations; the benchmark stays at five */
    static char one[256], many[16384];
    size_t len1 = 0;
    for (int i = 0; i < 25; i++) len1 += (size_t)snprintf(many + len1, sizeof many - len1,
        "[p%d]\nsettle = 1\nlength = 5\ncole = %d 0 0 0\nflight = 1\ncam = 0 1 2 3 4000 5 6\n", i, i * 100);
    OK(!pc_bench_tour_parse(many, &why) && pc_bench_tour_id() == id && pc_bench_count() == PCB_STATIONS);
    pc_bench_shots(1);
    OK(!pc_bench_tour_parse(many, &why) && !strcmp(why, "more than 24 stations"));
    *strstr(many, "[p24]") = 0;
    OK(pc_bench_tour_parse(many, &why) == 1 && pc_bench_count() == PCB_STATIONS_MAX && pc_bench_tour(23) && !pc_bench_tour(24));
    snprintf(one, sizeof one, "[a]\nsettle = 1\nlength = 5\ncole = 0 0 0 0\nflight = 1\ncam = 0 1 2 3 4000 5 6\n");
    OK(pc_bench_tour_parse(one, &why) == 1 && pc_bench_count() == 1 && !pc_bench_tour(1));
    OK(pc_bench_tour_parse(many, &why) == 1);
    {
        pc_bench_in pin = good();
        pc_bench_out po;
        int shots = 0, st, num, last = -1, held_places = 0;
        s_real = 0.0;
        pc_bench_ask(0);
        for (int i = 0; i < 40000; i++) {
            pc_bench_tick(&pin, &po);
            if (s_hold && po.place) held_places++;
            if (po.place) memcpy(pin.pos, po.pos, 12);
            bench_frame();
            if (pc_bench_shot_due(&st, &num)) { shots++; last = st * 100 + num; }
            if (po.restore) break;
        }
        OK(shots == 48 && last == 2301 && held_places > 0);
        OK(!pc_bench_active() && !pc_bench_ready() && !s_open && !strcmp(pc_bench_message(), "The pictures are taken."));
    }
    pc_bench_shots(0);
    OK(!pc_bench_tour_parse(many, &why));
    s_ntour = PCB_STATIONS;
    pc_bench_shots(1); OK(pc_bench_tour_parse(txt, &why) == 1 && pc_bench_tour_id() == id); pc_bench_shots(0);
    s_real = 1000.0;

    /* refusals, each with a sentence; none in play */
    pc_bench_in in = good();
    pc_bench_out o;
    OK(pc_bench_refusal(&in) == NULL);
    for (int k = 0; k < 7; k++) {
        in = good();
        if (k == 0) in.mission = 1; if (k == 1) in.scripted = 1; if (k == 2) in.gameplay = 0; if (k == 3) in.down = 1;
        if (k == 4) in.held = 1; if (k == 5) in.saving = 1; if (k == 6) in.camera_ok = 0;
        pc_bench_ask(0);
        pc_bench_tick(&in, &o);
        OK(!pc_bench_active() && !pc_bench_waiting() && strlen(pc_bench_message()) > 10 && !o.keep && !o.place && !o.restore);
    }
    /* a script waits instead: three quiet seconds of play */
    in = good(); in.gameplay = 0;
    pc_bench_ask(1);
    for (int i = 0; i < 1000; i++) pc_bench_tick(&in, &o);
    OK(pc_bench_waiting() && !pc_bench_active());
    in = good();
    int n = 0;
    while (!pc_bench_active() && n < 1000) { pc_bench_tick(&in, &o); n++; }
    OK(n == 180 && o.keep && o.seed && o.place && o.turn);

    /* stopped: everything goes back, once, and never before it was kept */
    float eye[3], at[3], fov; int cut;
    OK(pc_bench_camera(eye, at, &fov, &cut) && cut && fov == FOV);
    OK(pc_bench_camera(eye, at, &fov, &cut) && !cut);
    OK(pc_bench_save_blocked());
    pc_bench_stop("You stopped the benchmark.");
    pc_bench_tick(&in, &o);
    OK(o.restore && !o.place && !pc_bench_active() && !pc_bench_save_blocked() && !strcmp(pc_bench_message(), "You stopped the benchmark."));
    pc_bench_tick(&in, &o);
    OK(!o.restore && !o.keep);
    OK(!pc_bench_camera(eye, at, &fov, &cut));

    /* a mission that begins stops it; a camera cut of a few frames does not */
    pc_bench_ask(0); pc_bench_tick(&in, &o); OK(o.keep);
    in.gameplay = 0; for (int i = 0; i < 20; i++) pc_bench_tick(&in, &o);
    OK(pc_bench_active());
    in.gameplay = 1; pc_bench_tick(&in, &o); in.mission = 1; pc_bench_tick(&in, &o);
    OK(o.restore && !pc_bench_active());
    in = good();

    /* the clock: held while the tour's frames come, the game's own when they do not. The stamp of the last frame is the game's own
     * behind the tick (the world clock knows a new frame by it) and half a second old right before it */
    const unsigned long long tb = 0x123456789Aull;
    pc_bench_ask(0); pc_bench_tick(&in, &o); pc_bench_clock();
    OK(g_mem_a == kMostA && g_last_hi == 5 && g_last_lo == 6);           /* nobody said where a frame starts: not held */
    OK(!pc_bench_frame_start(tb) && g_last_hi == 5);
    pc_bench_tick(&in, &o); pc_bench_clock();
    OK(g_mem_a == kStep && g_mem_b == kStep && g_last_hi == 5 && g_last_lo == 6);
    OK(pc_bench_frame_start(tb) && ((unsigned long long)g_last_hi << 32 | g_last_lo) == tb - 39900000ull);
    OK(39900000.0 / 79800000.0 > 1.0 / 15.0 && 39900000.0 < 79800000.0);
    pc_bench_clock();                                     /* a pass without a world frame */
    g_last_hi = 5; OK(g_mem_a == kMostA && g_mem_b == kMostB && !pc_bench_frame_start(tb) && g_last_hi == 5);
    pc_bench_tick(&in, &o); pc_bench_clock();
    OK(g_mem_a == kStep && !pc_bench_frame_start(1000));                 /* (a timebase that has just begun) */
    s_tick_ms = now_ms() - 60000.0; pc_bench_clock();     /* the game left play: over, Cole's things wait for him */
    OK(g_mem_a == kMostA && !pc_bench_active());
    pc_bench_tick(&in, &o); OK(o.restore);
    /* the lab's beat: only while a guest's frames are held, and only when it asked for real time; a length out of bounds is 1/60 s */
    OK(!pc_bench_guest(1, 1.0f / 300.0f, 0, 0x80808080u)); pc_bench_clock();
    OK(s_holds && pc_bench_beat() == 0.0);
    pc_bench_guest_real(1); OK(fabs(pc_bench_beat() - 1.0 / 300.0) < 1e-8);
    pc_bench_guest(1, NAN, 0, 0x80808080u); OK(fabs(pc_bench_beat() - 1.0 / 60.0) < 1e-8);
    pc_bench_guest(1, 1e9f, 0, 0x80808080u); OK(fabs(pc_bench_beat() - 1.0 / 60.0) < 1e-8);
    pc_bench_guest(0, 0.0f, 0, 0x80808080u); OK(pc_bench_beat() == 0.0);
    pc_bench_clock(); OK(pc_bench_beat() == 0.0 && g_mem_a == kMostA); pc_bench_guest_real(0);
    g_mem_a = 0x11111111u; pc_bench_ask(0); pc_bench_tick(&in, &o); pc_bench_clock();
    OK(g_mem_a == 0x11111111u && g_mem_b == kMostB);      /* another game: hands off */
    pc_bench_stop("x"); pc_bench_tick(&in, &o); g_mem_a = kMostA;

    /* Cole holds on to something when a station begins: he lets go first, then he is placed; and if he never does, it stops */
    s_real = 0.0;
    pc_bench_ask(0); pc_bench_tick(&in, &o); OK(o.place);
    for (n = 0; n < 5000 && s_at == 0; n++) { if (s_t > s_tour[0].length - 1.0f && s_state == RUN) in.held = 1; pc_bench_tick(&in, &o); }
    OK(s_at == 1 && !o.place);
    int circle = 0; for (int i = 0; i < 32; i++) { pc_bench_tick(&in, &o); circle += (pc_bench_pad() & B_CIRCLE) != 0; OK(!o.place); }
    OK(circle == 16);
    in.held = 0; pc_bench_tick(&in, &o); OK(o.place && o.pos[2] == s_tour[1].cole[2]);
    pc_bench_tick(&in, &o); OK(!o.place);
    pc_bench_stop("x"); pc_bench_tick(&in, &o); OK(o.restore);
    pc_bench_ask(0); pc_bench_tick(&in, &o); in.held = 1; s_want = 1;
    for (n = 0; n < 5000 && pc_bench_active(); n++) pc_bench_tick(&in, &o);
    OK(n < 5000 && o.restore && strstr(pc_bench_message(), "held on"));
    in = good();
    /* a fast PC waits for the disk as long as a slow one */
    s_real = 1000.0; pc_bench_ask(0); pc_bench_tick(&in, &o);
    for (n = 0; n < 600; n++) pc_bench_tick(&in, &o);
    OK(s_state == SETTLE); s_enter_ms -= 10000.0; pc_bench_tick(&in, &o); OK(s_state == RUN);
    pc_bench_stop("x"); pc_bench_tick(&in, &o); s_real = 0.0;

    /* a whole tour, twice: the same orders on the same frames, whatever the PC's speed */
    static uint32_t trace[2]; int frames[2] = { 0 }, seeds = 0, places = 0;
    static pcb_run r;
    for (int run = 0; run < 2; run++) {
        pc_bench_ask(0);
        uint32_t h = 2166136261u;
        int restores = 0, keeps = 0;
        for (n = 0; n < 20000 && !pc_bench_ready(); n++) {
            pc_bench_tick(&in, &o);
            pc_bench_clock();
            keeps += o.keep; restores += o.restore;
            if (o.place) { memcpy(in.pos, o.pos, 12); if (!run) places++; }
            if (o.seed && !run) seeds++;
            if (pc_bench_active() && pc_bench_camera(eye, at, &fov, &cut)) {
                const uint32_t pad = pc_bench_pad();
                const unsigned char* p[] = { (const void*)eye, (const void*)at, (const void*)&pad, (const void*)&o.place };
                const size_t l[] = { 12, 12, 4, 4 };
                for (int k = 0; k < 4; k++) for (size_t b = 0; b < l[k]; b++) h = (h ^ p[k][b]) * 16777619u;
            }
            in.streaming = s_state == RUN && s_at == 3;
            g_draws += 100; g_awake = 7; g_tex += 1000; g_pose += 24; g_ps3_pace_wait_us += 1; g_own += 100;
            bench_frame();
            pc_bench_gpu_ms(3.0);
        }
        OK(keeps == 1 && restores == 1 && pc_bench_ready());
        trace[run] = h; frames[run] = n;
        pc_bench_take(&r);
        OK(!pc_bench_ready() && r.nparts == 6 && r.fixed_step && r.tour == id);
    }
    OK(trace[0] == trace[1] && frames[0] == frames[1]);
    printf("  a tour: %d frames of play, %d placings, %d seeds\n", frames[0], places, seeds);
    OK(seeds == 10);
    for (int i = 0; i < PCB_STATIONS; i++) {
        const pcb_part* p = &r.part[i];
        OK(abs(p->frames - (int)(s_tour[i].length * 60.0f + 0.5f)) <= 1);
        OK(fabsf(p->work[12] - 100.0f) < 0.01f && fabsf(p->work[8] - 7.0f) < 0.01f && fabsf(p->work[23] - 1024.0f) < 0.1f && p->work[0] == -1.0f);
        OK(fabsf(p->loading - (i == 3 ? 100.0f : 0.0f)) < 0.2f);
        OK(p->gpu_ms == 3.0f && p->fps > 0.0f && p->low1 > 0.0f && p->low1 <= p->fps * 1.01f);
    }
    OK(r.part[5].frames == r.part[0].frames + r.part[1].frames + r.part[2].frames + r.part[3].frames + r.part[4].frames);

    /* the sums */
    static float ms[1000];
    for (int i = 0; i < 1000; i++) ms[i] = 10.0f;
    OK(fabsf(pcb_low1(ms, 1000) - 100.0f) < 0.01f);
    for (int i = 0; i < 10; i++) ms[i * 7] = 50.0f;
    OK(fabsf(pcb_low1(ms, 1000) - 20.0f) < 0.01f && pcb_low1(ms, 0) == 0.0f && fabsf(pcb_low1(ms, 1) - 20.0f) < 0.01f);
    OK(pcb_limit(16.7f, 5.0f, 6.0f, 9.0f, 16.7f) == PCB_LIMIT_SCREEN && pcb_limit(16.7f, 5.0f, -1.0f, 9.0f, 16.7f) == PCB_LIMIT_SCREEN);
    OK(pcb_limit(25.0f, 8.0f, 24.0f, 0.0f, 16.7f) == PCB_LIMIT_GPU && pcb_limit(25.0f, 24.0f, 9.0f, 0.0f, 16.7f) == PCB_LIMIT_CPU);
    OK(pcb_limit(25.0f, 12.0f, -1.0f, 0.0f, 16.7f) == PCB_LIMIT_UNKNOWN && pcb_limit(0, 0, 0, 0, 0) == PCB_LIMIT_UNKNOWN);

    /* the file: written, read back, compared; broken ones refused */
    static char js[65536], js2[65536], t[65536];
    static pcb_run q, w;
    snprintf(r.when, sizeof r.when, "2026-12-22 14:03");
    pc_bench_info(&r, "Graphics card", "A \"card\" \\ 8 GB\n");
    pc_bench_info(&r, "Preset", "High");
    r.saves_held = 2;
    const int len = pc_bench_json(&r, js, sizeof js);
    OK(len > 1000 && pc_bench_json(&r, t, 500) == 0);
    OK(pc_bench_json_read(js, &q) && q.nparts == 6 && q.ninfo == 2 && !strcmp(pc_bench_info_get(&q, "Graphics card"), "A \"card\" \\ 8 GB "));
    OK(pc_bench_json(&q, js2, sizeof js2) == len && !strcmp(js, js2));
    for (int i = 0; i < len; i += 7) { memcpy(t, js, (size_t)i); t[i] = 0; pc_bench_json_read(t, &w); OK(w.nparts <= 6 && w.ninfo <= PCB_INFO_MAX); }
    OK(!pc_bench_json_read("", &w) && !pc_bench_json_read("{}", &w) && !pc_bench_json_read("[[[[[[[[[[[[[[1]]", &w) && !pc_bench_json_read(NULL, &w));
    OK(pc_bench_text(&r, t, sizeof t) > 500 && strstr(t, "Draw calls") && !strstr(t, "Entities"));
    FILE* f = fopen("work/tmp/bench_sample.json", "wb");
    if (f) { fwrite(js, 1, (size_t)len, f); fclose(f); }
    OK(pc_bench_changes(&r, &q, 5, t, sizeof t) == 0);
    q.part[5].work[12] = 150.0f; q.part[5].fps = r.part[5].fps * 0.5f; snprintf(q.info[1].value, sizeof q.info[1].value, "Low");
    OK(pc_bench_changes(&r, &q, 5, t, sizeof t) > 0 && strstr(t, "Draw calls: 100 -> 150 (+50%)") && strstr(t, "Preset: High -> Low"));
    OK(strstr(t, "Draw calls") < strstr(t, "Average fps"));
    q.tour ^= 1u;
    pc_bench_changes(&r, &q, 5, t, sizeof t);
    OK(strstr(t, "do not compare") == strstr(t, "do not") && strstr(t, "do not"));

    printf("%d passed, %d failed\n", pass, fail);
    return fail != 0;
}
