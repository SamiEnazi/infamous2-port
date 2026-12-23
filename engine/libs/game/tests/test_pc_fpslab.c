/* test_pc_fpslab.c -- the frame-rate lab without the game: a small made-up world (it falls, runs, jumps, throws) is played by the
 * lab's script at every rate; what is written down must be the same, and everything must go back at the end.
 *   clang -std=gnu17 -O1 -Wall -Wextra engine/libs/game/tests/test_pc_fpslab.c -o t && ./t [folder for the five files]
 * With a folder: tools/fpslab_compare.py can be tried on them (folder/fpslab-*.tsv; fpslab-120-bug.tsv jumps too high). */
#include "../pc_fpslab.c"

static int pass, fail;
#define OK(c) do { if (c) pass++; else { fail++; printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)

/* the world */
static struct { double q[3]; float p[3], v[3], yaw, cam, hp, en; int ground, fall, climb, held; float shot[3], shot_v[3]; double shot_age; int bug; uint32_t was, sticks; double ticks, own; } w;
static float person[3], car[3];
static void world_step(double dt, uint32_t b, uint32_t st)            /* (q: the exact place; the game's own is a float) */
{
    const uint32_t had = w.sticks ? w.sticks : MIDDLE;                 /* he runs and lights his thrusters by the pad of the frame before, as in the game */
    const float d = (float)dt, ly = (float)((int)(had >> 8 & 0xFF) - 128) / 127.0f, rx = (float)((int)(st >> 16 & 0xFF) - 128) / 127.0f;
    const float g = !w.ground && (w.was & B_R1) ? -350.0f : -1500.0f, was = w.v[2];
    w.fall = !w.ground && (w.was & B_R1) ? 2 : 0;
    w.cam += rx * 2.5f * d;
    if (w.ground && (b & B_CROSS) && !(w.was & B_CROSS)) { const float up = 700.0f * (w.bug ? 1.1f : 1.0f); w.ground = 0; w.q[2] += up * d - 750.0f * d * d; w.v[2] = up - 1500.0f * d; }
    else if (!w.ground) { w.v[2] += g * d; w.q[2] += 0.5 * (was + w.v[2]) * dt; }
    if (!w.ground && w.q[2] <= 0.0) { w.q[2] = 0.0; w.v[2] = 0.0f; w.ground = 1; }
    w.v[0] = -ly * 600.0f * cosf(w.yaw); w.v[1] = -ly * 600.0f * sinf(w.yaw);
    for (int i = 0; i < 2; i++) w.q[i] += w.v[i] * dt;
    for (int i = 0; i < 3; i++) w.p[i] = (float)w.q[i];
    if ((b & B_SQUARE) && !(w.was & B_SQUARE)) { memcpy(w.shot, w.p, 12); w.shot[2] += 150.0f; w.shot_v[0] = 2000.0f; w.shot_v[2] = 500.0f; w.shot_age = dt; }
    else if (w.shot_age > 0.0) { w.shot_v[2] -= 1500.0f * d; for (int i = 0; i < 3; i++) w.shot[i] += w.shot_v[i] * d; w.shot_age += dt; if (w.shot_age > 1.0) w.shot_age = 0.0; }
    w.en += 5.0f * d; if (w.en > 100.0f) w.en = 100.0f;
    w.hp += 10.0f * d; if (w.hp > 100.0f) w.hp = 100.0f;
    w.was = b; w.sticks = st;
    w.ticks += dt * 1440.0;
}
static int g_traffic;                                                  /* frames until the road is free */
static pc_fpslab_in look(double dt)
{
    pc_fpslab_in in;
    memset(&in, 0, sizeof in);
    in.gameplay = 1; in.cole = 0x40000000u; in.dt = (float)dt; in.scale = 1.0f;
    memcpy(in.pos, w.p, 12); memcpy(in.own_speed, w.v, 12);
    in.yaw = w.yaw; in.cam_yaw = w.cam; in.hp = w.hp; in.energy = w.en; in.hp_max = in.energy_max = 100.0f;
    in.ground = w.ground || (w.p[2] < 50.0f && w.v[2] != 0.0f);        /* the game's word: set until half a metre above it */
    in.own_step = (float)(w.own > 0.0 ? w.own : dt);
    in.pad = (w.was & B_CROSS ? 0x20u : 0u) | (w.was & B_R1 ? 0x100u : 0u);
    in.stick[0] = (float)((int)(w.sticks & 255u) - 128) / 127.0f; in.stick[1] = -(float)((int)(w.sticks >> 8 & 255u) - 128) / 127.0f;
    if (w.sticks == 0u) in.stick[0] = in.stick[1] = 0.0f;
    in.fall = w.fall; in.climb = w.climb; in.held = w.held; in.world_ticks = (uint32_t)(w.ticks + 0.5);
    const int need = pc_fpslab_need();
    if (need == FPL_NEED_SHOTS) {                                      /* one that lies ready somewhere, one that flies */
        in.things = 1 + (w.shot_age > 0.0);
        in.thing[0] = (fpl_thing){ 0x100, 55, 5, { -50000.0f, -26000.0f, 10.0f } };
        in.thing[1] = (fpl_thing){ 0x200, 55, 5, { w.shot[0], w.shot[1], w.shot[2] } };
    } else if (need == FPL_NEED_PERSON) { in.things = 1; in.thing[0] = (fpl_thing){ 0x300, 9, 5, { person[0], person[1], person[2] } }; }
    else if (need == FPL_NEED_CAR) { in.things = 1; in.thing[0] = (fpl_thing){ 0x400, 68, 0, { car[0], car[1], car[2] } }; in.driving = g_traffic > 0 && g_traffic-- > 0; }
    return in;
}
static int g_places, g_seeds, g_keeps, g_restores, g_kills, g_picks, g_odd, g_pushes, g_stuck, g_need;
static void hands(const pc_fpslab_out* o)
{
    g_keeps += o->keep; g_restores += o->restore; g_seeds += o->seed; g_picks += o->pick != 0;
    if (o->full) w.hp = w.en = 100.0f;
    if (o->low) { w.hp = 40.0f; w.en = 10.0f; }
    if (o->place) {
        g_places++;
        if (w.held) g_odd++;
        memcpy(w.p, o->pos, 12); for (int i = 0; i < 3; i++) w.q[i] = o->pos[i];
        w.v[0] = w.v[1] = w.v[2] = 0.0f; w.yaw = o->yaw; w.ground = 0;
        if (o->turn) w.cam = o->yaw;
    }
    if (o->pick) { const float at[3] = { -51000.0f, -26000.0f, 0.0f }; g_need = o->pick; if (g_need == FPL_NEED_CAR) memcpy(car, at, 12); pc_fpslab_picked(o->pick == FPL_NEED_CAR ? 3 : 1, at); }
    if (o->lift && g_need == FPL_NEED_PERSON) memcpy(person, o->pos, 12);
    if (o->lift && g_need == FPL_NEED_CAR && !g_stuck) memcpy(car, o->pos, 12);
    if (o->push) { g_pushes++; OK(fabsf(sqrtf(o->speed[0] * o->speed[0] + o->speed[1] * o->speed[1]) - PUSH) < 0.1f); }
    if (o->kill) g_kills++;
}
static void again(void)                                                /* the lab as at the start of the program */
{
    s_state = OFF; s_kept = 0; s_stop = NULL; s_said = ""; s_quiet = 0; s_off = 0.0f; s_refusal = NULL; s_fps = 0;
    memset(&w, 0, sizeof w);
    memcpy(w.p, s_scene[0].at, 12); w.ground = 1; w.hp = w.en = 100.0f; w.p[0] += 9000.0f;
    for (int i = 0; i < 3; i++) w.q[i] = w.p[i];
    g_places = g_seeds = g_keeps = g_restores = g_kills = g_picks = g_odd = g_pushes = 0;
}
static char* play(int fps, const char* scenes, int bug, int* frames)
{
    const char* why;
    again();
    pc_fpslab_fast(1);
    OK(pc_fpslab_ask(fps, scenes, &why) == 1 && !why);
    w.bug = bug;
    double dt = 1.0 / 60.0, next = dt;
    uint32_t b = 0, st = MIDDLE;
    int n = 0;
    for (; n < 400000 && !pc_fpslab_over(NULL); n++) {
        world_step(dt, b, st);
        const pc_fpslab_in in = look(dt);
        dt = next;                                                     /* the clock hears of a new length one frame late, as in the game */
        pc_fpslab_out o;
        if (s_state == SETTLE) s_enter_ms = -1e9;                      /* no waiting on the wall clock here */
        pc_fpslab_tick(&in, &o);
        hands(&o);
        if (o.on) next = (double)o.step; else next = 1.0 / 60.0;
        b = o.buttons; st = o.sticks;
    }
    if (frames) *frames = n;
    const size_t len = pc_fpslab_text(NULL, 0);
    char* t = malloc(len + 1);
    OK(pc_fpslab_text(t, len) == len);                                 /* too small by one: nothing written past it */
    OK(pc_fpslab_text(t, len + 1) == len && strlen(t) == len);
    return t;
}
static double got(const char* text, const char* scene, const char* what, int nth, double* t)   /* the nth event's value; its time */
{
    char head[40];
    const int l = snprintf(head, sizeof head, "\n!%s\t", scene);
    for (const char* p = text; (p = strstr(p, head)) != NULL; p++) {
        double at, v; char name[24];
        if (sscanf(p + l, "%lf\t%23[a-z_]\t%lf", &at, name, &v) == 3 && !strcmp(name, what) && nth-- == 0) { if (t) *t = at; return v; }
    }
    if (t) *t = -1.0;
    return -1.0;
}
static int count(const char* text, const char* s) { int n = 0; for (const char* p = text; (p = strstr(p, s)) != NULL; p++) n++; return n; }

int main(int argc, char** argv)
{
    static const int rate[] = { 30, 60, 120, 300, 1000 };
    enum { RATES = 5 };
    const char* why;

    /* the script: every press is on a frame's edge at 30, 60, 120, 300, and never later than one frame at 1000 */
    int total = 0;
    for (int i = 0; i < FPL_SCENES; i++) {
        const fpl_scene* s = pc_fpslab_scene(i);
        total += s->length;
        OK(s->length >= 60 && s->length <= 600 && s->settle >= 0.8f && fine(s->at[0], 1e5f) && fine(s->face, 3.15f));
        for (int r = 0; r < RATES; r++) {
            uint32_t was = ~0u;
            int edges60 = 0, edges = 0;
            for (int k = 0; k < s->length * 2; k++) { uint32_t b, st; pc_fpslab_script(s, k, 60, &b, &st); edges60 += b != was; was = b; }
            was = ~0u;
            for (int k = 0; k * 30 < s->length * rate[r]; k++) {
                uint32_t b, st, b2, st2;
                pc_fpslab_script(s, k, rate[r], &b, &st);
                edges += b != was; was = b;
                if (s->heard) {                                        /* the frame after this one, in which the game has it, lies in the 1/30 s after the press's at any rate */
                    if (rate[r] % 30 || k + 1 < rate[r] / 30) continue;
                    pc_fpslab_script(s, (int)((long long)(k + 1) * 30 / rate[r]) - 1, 30, &b2, &st2);
                    if (b != b2 || st != st2) { fail++; printf("FAILED %s at %d fps, frame %d: heard at another time\n", s->name, rate[r], k); break; }
                    continue;
                }
                pc_fpslab_script(s, (int)((long long)k * 30 / rate[r]) * 2, 60, &b2, &st2);     /* the 1/30 s it lies in */
                if (b != b2 || st != st2) { fail++; printf("FAILED %s at %d fps, frame %d\n", s->name, rate[r], k); break; }
            }
            OK(edges == edges60);
        }
    }
    OK(pc_fpslab_scene(-1) == NULL && pc_fpslab_scene(FPL_SCENES) == NULL);
    printf("  %.1f s of game time in %d scenes: %d frames at 300\n", total / 30.0, (int)FPL_SCENES, total * 10);
    OK(total * 10 < 22000);

    /* asking */
    again();
    OK(!pc_fpslab_ask(59, NULL, &why) && why); OK(!pc_fpslab_ask(0, NULL, &why) && why); OK(!pc_fpslab_ask(60, "jump,nothing", &why) && why);
    OK(pc_fpslab_asked() == 0 && !pc_fpslab_over(NULL));

    /* the whole of it at every rate: the same made-up world, the same numbers */
    double height[RATES], lost[RATES], air[RATES], fell[RATES], boom[RATES], far_[RATES], ticks[RATES];
    for (int r = 0; r < RATES; r++) {
        int frames;
        char* t = play(rate[r], NULL, 0, &frames);
        OK(g_keeps == 1 && g_restores == 1 && g_kills == 1 && g_picks == 2 && g_odd == 0);
        OK(g_seeds == 2 * FPL_SCENES);
        OK(g_pushes == 1 && apart(car, s_scene[8].at) > 700.0f && apart(car, s_scene[8].at) < 900.0f && !strstr(t, "# car not moved") && !strcmp(s_scene[8].name, "blast"));
        OK(strstr(t, "# complete\n") != NULL && !strstr(t, "# stopped") && !strstr(t, "nan") && !strstr(t, "inf\t"));
        OK(count(t, "\n!") > 60 && count(t, "\tstart\t") == FPL_SCENES && count(t, "\tend\t") == FPL_SCENES);
        OK(count(t, " wrong 0 scaled 0 ") == FPL_SCENES && count(t, " own 0 least 1.000 by -1 longest ") == FPL_SCENES && count(t, "# pace fast\n") == 1);
        OK(count(t, "\n# pad ") == FPL_SCENES && strstr(t, "\n# pad fall script 0 from -1.000 for 0.000 stick 0.00 0.00 from -1.000 game 0 from -1.000 for 0.000 stick 0.00 0.00 from -1.000\n"));
        { const char* q = strstr(t, "\n# pad runjump "); unsigned sb = 0, gb = 0; float s0 = 0, s1 = 0, g0 = 0, g1 = 0, sx = 0, sy = 0, gx = 0, gy = 0, sf = 0, gf = 0;      /* the game saw what the script pressed, in the same frames */
          OK(q && sscanf(q, "\n# pad runjump script %x from %f for %f stick %f %f from %f game %x from %f for %f stick %f %f from %f", &sb, &s0, &s1, &sx, &sy, &sf, &gb, &g0, &g1, &gx, &gy, &gf) == 12);
          OK(sb == B_CROSS && gb == 0x20 && fabsf(s0 - 1.2f) < 0.0021f && s0 == g0 && fabsf(s1 - 1.0f / 30) < 0.0021f && s1 == g1 && sy == -1.0f && gy == 1.0f && sf == 0.0f && gf == 0.0f); }
        { double read, lean; const double v = got(t, "jump", "read", 0, &read); got(t, "runjump", "read_stick", 0, &lean);      /* when the game had the press; held until he is in the air */
          OK(v == 0.0 && fabs(read - 0.2) < 0.0011 && fabs(lean) < 1e-9 && count(t, "\n!jump\t") > 3 && strstr(t, "\tread\t0\t") && strstr(t, "\t00000020\n"));
          got(t, "jump", "read", 1, &read); OK(read == -1.0); }
        for (int i = 0; i < FPL_SCENES; i++) {                         /* a row every 1/30 s, no more, no less */
            char head[40]; snprintf(head, sizeof head, "\n%s\t", s_scene[i].name);
            if (count(t, head) != s_scene[i].length + 1) { fail++; printf("FAILED %s at %d: %d rows, not %d\n", s_scene[i].name, rate[r], count(t, head), s_scene[i].length + 1); }
            double end; got(t, s_scene[i].name, "end", 0, &end);
            OK(fabs(end - s_scene[i].length / 30.0) < 0.0011);
        }
        double off, on;
        height[r] = got(t, "jump", "top", 0, NULL); got(t, "jump", "off_ground", 0, &off); got(t, "jump", "on_ground", 0, &on); air[r] = on - off;
        got(t, "fall", "on_ground", 0, &fell[r]);
        got(t, "grenade", "thrown", 0, &off); got(t, "grenade", "gone", 0, &on); boom[r] = on - off;
        OK(got(t, "grenade", "thrown", 0, NULL) == 55 && got(t, "grenade", "thrown", 1, NULL) == -1);       /* only the one that flies */
        OK(got(t, "glide", "fall_state", 0, NULL) == 2 && got(t, "lateglide", "fall_state", 0, NULL) == 2 && got(t, "steer", "fall_state", 0, NULL) == 2);
        { const char* g = strstr(t, "\nlateglide\t2.0"); float q[3] = { 0 }; double at = 0; OK(g && sscanf(g, "\nlateglide\t%lf\t%f\t%f\t%f", &at, &q[0], &q[1], &q[2]) == 4); lost[r] = q[2]; }
        double a, b; a = got(t, "street", "world_ticks", 0, NULL); b = got(t, "street", "world_ticks", 1, NULL); ticks[r] = b - a;
        const char* p = strstr(t, "\nrun\t3.5"); float x0[3] = { 0 }; double tt = 0; if (p) sscanf(p, "\nrun\t%lf\t%f\t%f\t%f", &tt, &x0[0], &x0[1], &x0[2]);
        const float d = apart(x0, s_scene[2].at); far_[r] = d;
        printf("  %4d fps: %6d frames; jump %.1f cm, %.3f s in the air; fell 20 m in %.3f s; grenade %.3f s; ran %.0f cm; %.0f ticks\n", rate[r], frames,
               height[r], air[r], fell[r], boom[r], far_[r], ticks[r]);
        if (argc > 1) { char f[300]; snprintf(f, sizeof f, "%s/fpslab-%d.tsv", argv[1], rate[r]); FILE* q = fopen(f, "wb"); if (q) { fputs(t, q); fclose(q); } }
        free(t);
    }
    for (int r = 1; r < RATES; r++) OK(fabs(lost[r] - lost[0]) < (r < 4 ? 0.5 : 3.0));        /* the gliding scenes: the game has the press at the same moment */
    for (int r = 0; r < RATES; r++) {
        OK(fabs(height[r] - 163.3) < 3.0); OK(fabs(air[r] - 0.933) < 0.035); OK(fabs(fell[r] - 1.633) < 0.035);
        OK(fabs(boom[r] - 1.0) < 0.035); OK(fabs(far_[r] - 1200.0) < 1.0); OK(fabs(ticks[r] - 28800.0) <= 2.0);
    }

    /* Cole's own time stood still (the first run in the game): the file says it */
    { const char* const only = "jump, run"; again(); OK(pc_fpslab_ask(60, only, &why)); w.own = 0.004;
      pc_fpslab_out o; uint32_t b = 0, st = MIDDLE;
      for (int n = 0; n < 5000 && !pc_fpslab_over(NULL); n++) { world_step(1.0 / 60, b, st); const pc_fpslab_in in = look(1.0 / 60); if (s_state == SETTLE) s_enter_ms = -1e9; pc_fpslab_tick(&in, &o); hands(&o); b = o.buttons; st = o.sticks; }
      char* t = malloc(TEXT); pc_fpslab_text(t, TEXT);
      OK(strstr(t, "# frames jump 132 wrong 0 ") && strstr(t, " own 132 ") && strstr(t, " own 210 ")); free(t); }

    /* the press comes late or never does anything: it is held up to its limit, a third of a second to a whole one, and the file says when the
     * game read it; the frames' length by the wall clock, who slows the world down */
    { const int late = 9, slow = 17;
      again(); pc_fpslab_fast(0); OK(pc_fpslab_ask(60, "jump", &why));
      pc_fpslab_out o; uint32_t b = 0, st = MIDDLE; int held = 0, first = -1;
      for (int n = 0; n < 5000 && !pc_fpslab_over(NULL); n++) {
          pc_fpslab_in in = look(1.0 / 60);
          const int k = s_state == RUN ? s_k + 1 : 0;                  /* the frame that ends now */
          in.pad = b & B_CROSS && ++held > late ? 0x20 : 0; if (in.pad && first < 0) first = k - 1;
          in.fall_scale = 1.0f;
          if (k == 40) { in.scale = 0.8f; in.slow_by = slow - 3; in.own_step = 0.8f / 60; }        /* something else */
          if (k >= 50 && k < 60) { in.fall_scale = in.scale = 1.0f - 0.03f * (float)(k - 50); in.slow_by = slow; in.own_step = (1.0f - 0.03f * (float)(k > 50 ? k - 51 : 0)) / 60; }     /* a fast fall: the frame's length is one frame behind */
          if (k == 60) in.own_step = 0.73f / 60;
          if (k == 41) s_before_ms -= 250.0;
          if (s_state == SETTLE) s_enter_ms = -1e9;
          pc_fpslab_tick(&in, &o); hands(&o); b = o.buttons; st = o.sticks; w.ground = 1; w.v[2] = 0.0f; }
      (void)st;
      char* t = malloc(TEXT); pc_fpslab_text(t, TEXT); double read; got(t, "jump", "read", 0, &read);
      OK(held == 60 && first == 12 + late && fabs(read - first / 60.0) < 1e-4 && strstr(t, "# pace real\n"));
      const char* q = strstr(t, "\n# frames jump "); int scaled = 0, by = 0; int own = -1, falling = 0; float real = -1, least = 0, longest = 0;
      OK(q && sscanf(q, "\n# frames jump 132 wrong 0 scaled %d real %f own %d least %f by %d longest %f falling %d", &scaled, &real, &own, &least, &by, &longest, &falling) == 7);
      OK(scaled == 1 && falling == 9 && own == 0 && by == slow && fabsf(least - 0.73f) < 1e-3f && longest >= 250.0f && longest < 1000.0f && real >= 0.0f && real < 5.0f);
      free(t); pc_fpslab_fast(1); }

    /* the text after every scene: whole scenes, and the beginning of what the whole file will be; how long it takes in seconds */
    { again(); OK(pc_fpslab_so_far(NULL, NULL, 0) == 0 || s_over_n > 0); OK(pc_fpslab_ask(30, NULL, &why));
      int n = 0, last = 0, bad = 0; double dt = 1.0 / 60, all = 0.0; uint32_t b = 0, st = MIDDLE; pc_fpslab_out o; size_t len = 0;
      char* part = malloc(TEXT);
      for (; n < 60000 && !pc_fpslab_over(NULL); n++) {
          world_step(dt, b, st); const pc_fpslab_in in = look(dt); if (s_state == SETTLE) s_enter_ms = -1e9;
          pc_fpslab_tick(&in, &o); hands(&o); b = o.buttons; st = o.sticks; if (o.on) all += dt; dt = o.on ? (double)o.step : 1.0 / 60;
          int scenes; const size_t l = pc_fpslab_so_far(&scenes, NULL, 0);
          if (scenes != last) { bad += scenes != last + 1 || l <= len; last = scenes; len = l; pc_fpslab_so_far(NULL, part, TEXT); bad += strlen(part) != l || count(part, "\n# frames ") != scenes || part[l - 1] != '\n' || strstr(part, "# complete") != NULL; }
      }
      char* t = malloc(TEXT); pc_fpslab_text(t, TEXT);
      OK(last == FPL_SCENES && !bad && !strncmp(part, t, len) && strlen(t) > len);
      printf("  the whole lab at 30 fps: %.1f s\n", all); OK(all - 3 * EXTRA > 92.0 && all - 3 * EXTRA < 102.0);      /* (there is no cathedral here: the glides wait for their ground as long as they may) */ free(t); free(part); }

    /* a few scenes only; a world that jumps too high shows it */
    { char* t = play(120, "jump, glide", 1, NULL);
      OK(count(t, "\tstart\t") == 2 && strstr(t, "\n!jump\t") && strstr(t, "\n!glide\t") && !strstr(t, "\n!run\t"));
      OK(got(t, "jump", "top", 0, NULL) > 190.0); free(t);
      t = play(120, NULL, 1, NULL);
      if (argc > 1) { char f[300]; snprintf(f, sizeof f, "%s/fpslab-120-bug.tsv", argv[1]); FILE* q = fopen(f, "wb"); if (q) { fputs(t, q); fclose(q); } }
      free(t); }

    /* the game's own events */
    again(); OK(pc_fpslab_ask(60, "bolts", &why));
    { pc_fpslab_out o;
      for (int n = 0; n < 2000 && s_state != RUN; n++) { world_step(1.0 / 60, 0, MIDDLE); const pc_fpslab_in in = look(1.0 / 60); if (s_state == SETTLE) s_enter_ms = -1e9; pc_fpslab_tick(&in, &o); hands(&o); }
      const uint32_t kind[3] = { 0, 4, 4 }, value[3] = { 0x40000000u, 2, 7 };
      pc_fpslab_bus(80, 3, kind, value); pc_fpslab_bus(5, 3, kind, value); pc_fpslab_bus(80, 0, kind, value); pc_fpslab_bus(80, -1, kind, value);
      char* t = malloc(TEXT); pc_fpslab_text(t, TEXT);
      double at; OK(got(t, "bolts", "power", 0, &at) == 2 && fabs(at - 1.0 / 60) < 1e-4 && strstr(t, "40000000") && count(t, "\tpower\t") == 3);

      /* a stop, a mission, a cutscene, no health: everything goes back, once */
      pc_fpslab_stop("You stopped the benchmark.");
      pc_fpslab_in in = look(1.0 / 60);
      OK(!pc_fpslab_over(NULL)); pc_fpslab_tick(&in, &o); OK(o.restore == 1 && !o.on && !o.buttons && o.sticks == MIDDLE);
      const char* said = NULL; OK(pc_fpslab_over(&said) && !strcmp(said, "You stopped the benchmark."));
      pc_fpslab_tick(&in, &o); OK(!o.restore && !o.on && !o.place);
      for (int k = 0; k < 4; k++) {
          again(); OK(pc_fpslab_ask(300, "run", &why));
          for (int n = 0; n < 190; n++) { in = look(1.0 / 60); pc_fpslab_tick(&in, &o); hands(&o); }
          OK(o.on && s_state == SETTLE);
          int n = 0;
          for (; n < 400 && !pc_fpslab_over(NULL); n++) {
              in = look(1.0 / 300); if (k == 0) in.mission = 1; if (k == 1) in.down = 1; if (k == 2) in.scripted = 1; if (k == 3) in.gameplay = 0;
              pc_fpslab_tick(&in, &o); hands(&o);
          }
          OK(g_restores == 1 && (k < 2 ? n == 1 : n > 200 && n < 240));      /* a camera cut of a moment does not stop it */
      }

      /* refused: it waits, for ever if need be; the quiet seconds begin again */
      again(); OK(pc_fpslab_ask(60, NULL, &why));
      for (int n = 0; n < 1000; n++) { in = look(1.0 / 60); if (n % 100 == 99) in.refusal = "Not during a mission."; pc_fpslab_tick(&in, &o); if (o.on || o.keep) fail++; }
      OK(s_state == WAIT && g_keeps == 0);

      /* he holds on to something: Circle first, then he is put there; and if he never lets go, it stops */
      for (int never = 0; never < 2; never++) {
          again(); OK(pc_fpslab_ask(60, "jump", &why)); w.held = 1;
          int circles = 0, n = 0;
          for (; n < 1500 && !pc_fpslab_over(NULL) && (never || s_state != RUN); n++) {
              in = look(1.0 / 60); if (n > 300 && !never) w.held = 0;
              if (s_state == SETTLE) s_enter_ms = -1e9;
              world_step(1.0 / 60, 0, MIDDLE);
              pc_fpslab_tick(&in, &o); if (!w.held) hands(&o); else { g_restores += o.restore; g_odd += o.place; } circles += (o.buttons & B_CIRCLE) != 0;
          }
          OK(circles > 20 && g_odd == 0 && (never ? s_state == OVER && g_restores == 1 : s_state == RUN && g_places >= 1));
      }

      /* bad numbers from the game: no crash, no NaN in what is asked of it */
      again(); OK(pc_fpslab_ask(1000, NULL, &why));
      for (int n = 0; n < 400000 && !pc_fpslab_over(NULL); n++) {
          in = look(1.0 / 1000); if (n > 400) { in.dt = n % 7 == 0 ? NAN : n % 7 == 1 ? 1e9f : n % 7 == 2 ? 0.0f : n % 7 == 3 ? -1.0f : 0.001f; }
          if (n > 400 && n % 5 == 0) in.cam_yaw = NAN;
          if (s_state == SETTLE) s_enter_ms = -1e9;
          pc_fpslab_tick(&in, &o);
          if (o.pick) { const float at[3] = { NAN, 0, 0 }; pc_fpslab_picked(3, at); }
          if (!isfinite(o.pos[0]) || !isfinite(o.yaw) || !(o.step > 0.0f && o.step < 0.05f)) { fail++; break; }
      }
      OK(s_state == OVER);
      pc_fpslab_text(t, TEXT); OK(strstr(t, "# missing blast") && strstr(t, "# missing ragdoll") && !strstr(t, " wrong 0 "));

      /* the game stops: it is over without the game's help */
      again(); OK(pc_fpslab_ask(60, NULL, &why));
      for (int n = 0; n < 200; n++) { in = look(1.0 / 60); pc_fpslab_tick(&in, &o); }
      OK(!pc_fpslab_over(NULL)); s_tick_ms -= LOST_MS + 1000.0; OK(pc_fpslab_over(&said) && *said);
      free(t); }

    /* a car that would not be moved: Cole goes to it */
    g_stuck = 1;
    { char* t = play(60, "blast", 0, NULL);
      OK(count(t, "cars drive there") == 0);
      OK(count(t, "# car not moved: it is at -51000 -26000 0\n") == 1 && strstr(t, "# complete\n") && s_moved == 2 && g_picks == 1 && g_places >= 2);
      OK(fabsf(sqrtf((w.p[0] + 51000.0f) * (w.p[0] + 51000.0f) + (w.p[1] + 26000.0f) * (w.p[1] + 26000.0f)) - 450.0f) < 5.0f);
      free(t); }
    g_stuck = 0;
    /* traffic on the road: it waits, but not for ever */
    for (int i = 0; i < 2; i++) {
        g_traffic = i ? 1000000 : 600;
        int frames;
        char* t = play(60, "blast", 0, &frames);
        OK(strstr(t, "# complete\n") && g_picks == 1 && count(t, "# blast: 1 cars drive there\n") == i && frames > (i ? 1300 : 700) && frames < (i ? 2200 : 1500));
        free(t);
    }
    g_traffic = 0;

    /* the places from a file */
    again();
    OK(pc_fpslab_places("; a note\n climb = 1 2 3 0.5\r\nglide = 4 5 6\nglide.from = 7 8 9\n", &why) == 1 && !why);
    OK(s_scene[4].at[1] == 2.0f && s_scene[4].face == 0.5f && s_scene[11].at[2] == 6.0f && s_scene[11].face > 3.0f && s_scene[11].from[0] == 7.0f);
    { fpl_scene was[FPL_SCENES]; memcpy(was, s_scene, sizeof was);
      static const char* const bad[] = { "climb = 1 2\n", "nothing = 1 2 3 4\n", "climb = nan 2 3 4\n", "climb = 1 2 3 99\n", "climb = 1e9 0 0 0\n", "climb.from = 1 2 3\n", "run = 5 6 7 1\nx\n", "=" };
      for (int i = 0; i < 8; i++) { OK(!pc_fpslab_places(bad[i], &why) && why); OK(!memcmp(was, s_scene, sizeof was)); } }

    /* the text is full: whole lines only, and the file says so */
    again(); OK(pc_fpslab_ask(60, NULL, &why));
    for (int i = 0; i < 200000; i++) pc_fpslab_note("line %d of a very long story that never ends", i);
    { const size_t n = pc_fpslab_text(NULL, 0); char* t = malloc(n + 1); OK(pc_fpslab_text(t, n + 1) == n && n < TEXT + 100 && !strcmp(t + n - 27, "# cut the text did not fit\n") && t[n - 28] == '\n'); free(t); }

    printf("%d passed, %d failed\n", pass, fail);
    return fail != 0;
}
