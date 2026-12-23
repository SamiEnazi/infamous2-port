/* Host test of the resolution controller: clang -std=c11 -I engine/libs/video engine/libs/video/tests/test_pc_drs.c engine/libs/video/pc_drs.c */
#include "pc_drs.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

/* a GPU whose frame costs full_ms at the top rung, `fixed` of it not scaling */
static double cost(const pc_drs* d, double full_ms, double fixed)
{
    const double a = (double)d->q[d->at] / d->q[0];
    return full_ms * (fixed + (1.0 - fixed) * a * a);
}
static void run(pc_drs* d, double* now, double seconds, double full_ms, double cpu_ms, int honest)
{
    const double end = *now + seconds * 1000.0;
    while (*now < end) {
        const double g = cost(d, full_ms, 0.3);
        const double frame = fmax(16.667, fmax(g, cpu_ms));
        pc_drs_sample(d, g, d->at, 16.667, frame, honest, *now);
        *now += frame;
    }
}

int main(void)
{
    pc_drs d;
    double now = 1000.0;

    pc_drs_init(&d, 18, 12, 4);
    CHECK(d.n == 4 && d.q[0] == 18 && d.q[1] == 16 && d.q[2] == 14 && d.q[3] == 12);
    pc_drs_init(&d, 12, 8, 4);
    CHECK(d.n == 4 && d.q[0] == 12 && d.q[3] == 8);
    pc_drs_init(&d, 12, 12, 4);
    CHECK(d.n == 1);

    /* a light scene stays at the top */
    pc_drs_init(&d, 18, 12, 4);
    run(&d, &now, 20, 10.0, 5.0, 1);
    CHECK(d.at == 0 && d.downs == 0);

    /* a heavy scene goes down within a fraction of a second and then stays put */
    run(&d, &now, 0.5, 19.0, 5.0, 1);
    CHECK(d.at >= 1);
    run(&d, &now, 60, 19.0, 5.0, 1);
    CHECK(cost(&d, 19.0, 0.3) <= 16.667 * 0.92);
    CHECK(d.ups + d.downs <= 3);

    /* the load goes: back to the top, one rung at a time */
    run(&d, &now, 120, 9.0, 5.0, 1);
    CHECK(d.at == 0);

    /* CPU-limited with a GPU under budget: nothing moves */
    pc_drs_init(&d, 18, 12, 4);
    run(&d, &now, 30, 12.0, 30.0, 1);
    CHECK(d.at == 0 && d.downs == 0);
    /* CPU-limited, the GPU over the target but idle most of the frame: still nothing */
    run(&d, &now, 30, 18.0, 33.0, 1);
    CHECK(d.at == 0 && d.downs == 0);
    /* v-sync (interval not honest) and a GPU over the target: it goes down */
    run(&d, &now, 2, 18.0, 33.0, 0);
    CHECK(d.at >= 1);

    /* a lone hitch does nothing */
    pc_drs_init(&d, 18, 12, 4);
    run(&d, &now, 2, 10.0, 5.0, 1);
    pc_drs_sample(&d, 120.0, d.at, 16.667, 120.0, 1, now);
    run(&d, &now, 2, 10.0, 5.0, 1);
    CHECK(d.at == 0 && d.downs == 0);

    /* no pumping: a load right at the edge changes rarely over five minutes */
    pc_drs_init(&d, 18, 12, 4);
    for (int i = 0; i < 150; i++) run(&d, &now, 2, (i & 1) ? 17.5 : 13.0, 5.0, 1);
    CHECK(d.downs + d.ups <= 24);

    /* bad numbers are ignored */
    pc_drs_init(&d, 18, 12, 4);
    for (int i = 0; i < 100; i++) {
        pc_drs_sample(&d, NAN, 0, 16.667, 16.667, 1, now);
        pc_drs_sample(&d, -5.0, 0, 16.667, 16.667, 1, now);
        pc_drs_sample(&d, INFINITY, 0, 16.667, 16.667, 1, now);
        pc_drs_sample(&d, 20.0, 0, 0.0, 0.0, 1, now);
        pc_drs_sample(&d, 20.0, 3, 16.667, 20.0, 1, now);
        now += 16.0;
    }
    CHECK(d.at == 0);

    CHECK(pc_auto_level(4096, 0, 8, 1080) == 0);     /* GTX 1050 Ti */
    CHECK(pc_auto_level(16000, 1, 8, 1080) == 0);    /* integrated */
    CHECK(pc_auto_level(6144, 0, 6, 1080) == 1);
    CHECK(pc_auto_level(8192, 0, 8, 1440) == 2);
    CHECK(pc_auto_level(12288, 0, 8, 1440) == 3);
    CHECK(pc_auto_level(12288, 0, 8, 1080) == 2);
    CHECK(pc_auto_level(12288, 0, 4, 2160) == 1);
    CHECK(pc_auto_level(0, 0, 0, 0) == 2);

    /* which targets are separate: everything from 6 GB; below it, other shapes and the known ones */
    CHECK(pc_drs_separate(8192, 1, 0));
    CHECK(pc_drs_separate(5900, 1, 0));                  /* a "6 GB" card reports a little less */
    CHECK(!pc_drs_separate(4096, 1, 0));
    CHECK(pc_drs_separate(4096, 1, 1));
    CHECK(pc_drs_separate(4096, 0, 0));
    CHECK(!pc_drs_separate(0, 1, 0));                    /* unknown: short */
    CHECK(pc_drs_screen(320, 180, 1280, 720));
    CHECK(!pc_drs_screen(40, 22, 1280, 720));
    CHECK(!pc_drs_screen(1, 1, 1280, 720));
    CHECK(pc_drs_builtin(1280, 720, 1) && pc_drs_builtin(512, 288, 1));
    CHECK(!pc_drs_builtin(1280, 720, 0) && !pc_drs_builtin(1024, 1024, 1));

    /* when a change is held */
    CHECK(pc_drs_want(0, 2, 0, 0) == 2);
    CHECK(pc_drs_want(0, 2, 0, 1) == 0);
    CHECK(pc_drs_want(2, 0, 0, 3) == 2);
    CHECK(pc_drs_want(2, 3, 1, 0) == 0);
    CHECK(pc_drs_want(2, 3, 1, 1) == 2);

    /* memory: a step goes, never below two */
    CHECK(pc_drs_budget_mb(4096) == 682);
    CHECK(pc_drs_budget_mb(24576) == 1536);
    CHECK(pc_drs_over(700, 682, 4) && !pc_drs_over(600, 682, 4) && !pc_drs_over(900, 682, 2));

    /* the marks' file */
    {
        const pc_drs_shape in[2] = { { 320, 180, 37, 23 }, { 1280, 720, 37, 23 } };
        pc_drs_shape out[8];
        char text[256];
        CHECK(pc_drs_marks_print(text, sizeof text, in, 2) > 0);
        CHECK(pc_drs_marks_parse(text, out, 8) == 2 && !memcmp(in, out, sizeof in));
        CHECK(pc_drs_marks_parse(text, out, 1) == 1);
        CHECK(pc_drs_marks_parse("drsmarks 0\n320 180 37 23\n", out, 8) == 0);
        CHECK(pc_drs_marks_parse("garbage", out, 8) == 0);
        CHECK(pc_drs_marks_parse("drsmarks 1\n320 x\n", out, 8) == 0);
        CHECK(pc_drs_marks_parse(NULL, out, 8) == 0);
        CHECK(pc_drs_marks_print(text, 8, in, 2) == 0);
    }

    printf(fails ? "pc_drs: %d FAILED\n" : "pc_drs: all passed\n", fails);
    return fails ? 1 : 0;
}
