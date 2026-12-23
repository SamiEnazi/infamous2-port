/* Host test: the AI's points of interest in the world's grid of moving things (natives/main/ai_target.cpp, track C1b)
 * against every point asked one by one: the same points, in the array's order. Points move, come, go, change places in the
 * array, are there twice, are not finite; the characters' places too. Built and run by space_world_host.py. */
#include "ai_target.cpp"
void ai_target_grid_clock(int on, int tier);
namespace game {
int ai_target_grid_test()
{
    static uint32_t seed = 99;
    auto rnd = []() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; };
    auto in = [&](float a, float b) { return a + (b - a) * ((float)(rnd() >> 8) / 16777216.0f); };
    const Addr manager = 0x01000000, array = 0x01000100;
    store32(manager + kMgrPoints, array);
    uint64_t asked = 0, wrong = 0, inside = 0, frames = 0, own = 0, points = 0;
    Stats st = Stats();
    uint32_t next = 0x01100000;
    for (int world = 0; world < 80; world++) {
        const float span = world % 3 ? 20000.0f : 800.0f;
        const bool nj = world % 5 != 0;
        s_points = world < 4 ? (uint32_t)world : 5 + rnd() % 900;
        auto sphere = [&]() {
            const float reach = rnd() % 25 == 0 ? in(2000, 9000) : rnd() % 30 == 0 ? 0.0f : in(100, 900);
            Sphere s = {in(-span, span), in(-span, span), in(-300, 300), reach * reach};
            if (rnd() % 60 == 0) (&s.x)[rnd() % 4] = rnd() % 2 ? __builtin_nanf("") : __builtin_inff();
            if (rnd() % 90 == 0) s.x = 3e30f;
            return s;
        };
        for (uint32_t i = 0; i < s_points; i++) { store32(array + 4 * i, next += 0x130); s_sphere[i] = sphere(); }
        for (int frame = 0; frame < 60; frame++) {
            for (uint32_t k = rnd() % 6; k > 0 && s_points; k--) {
                const uint32_t i = rnd() % s_points, j = rnd() % s_points, what = rnd() % 8;
                const Addr a = load32(array + 4 * i), b = load32(array + 4 * j);
                if (what < 4) { s_sphere[i].x += in(-300, 300); s_sphere[i].y += in(-300, 300); }
                else if (what == 4) { store32(array + 4 * i, b); store32(array + 4 * j, a); const Sphere t = s_sphere[i]; s_sphere[i] = s_sphere[j]; s_sphere[j] = t; }
                else if (what == 5) { store32(array + 4 * i, load32(array + 4 * (s_points - 1))); s_sphere[i] = s_sphere[s_points - 1]; s_points--; }
                else if (what == 6 && s_points < 1000) { store32(array + 4 * s_points, next += 0x130); s_sphere[s_points++] = sphere(); }
                else if (rnd() % 20 == 0) store32(array + 4 * i, b);           /* one is there twice */
            }
            frames++; points += s_points;
            s_shared = putPoints(array, nj, st);
            if (!s_shared) { own++; buildGrid(nj, st); }
            for (int q = 0; q < 40; q++) {
                float p[3] = {in(-span, span), in(-span, span), in(-300, 300)};
                if (s_points && rnd() % 2) { const Sphere& s = s_sphere[rnd() % s_points]; const float r = __builtin_sqrtf(s.reach2); p[0] = s.x + r * (rnd() % 3 ? in(-1, 1) : 1.0f); p[1] = s.y; p[2] = s.z; }
                if (rnd() % 200 == 0) p[rnd() % 3] = __builtin_nanf("");
                const Vec place = _mm_setr_ps(p[0], p[1], p[2], 1.0f);
                static uint32_t mine[kMaxPoints], all[kMaxPoints];
                const uint32_t n = gridInReach(place, nj, mine, st), m = allInReach(place, nj, all);
                asked++; inside += m;
                if (n != m || memcmp(mine, all, 4 * n)) { if (wrong++ < 5) printf("  world %d frame %d: %u points in reach, asked one by one %u\n", world, frame, n, m); }
            }
        }
    }
    printf("AI points: %llu questions, %llu not the same; %.1f points in reach, %.0f points a frame of which %.1f put anew, %.1f tests a question, %llu of %llu frames in the frame's own grid\n",
           (unsigned long long)asked, (unsigned long long)wrong, (double)inside / (double)asked, (double)points / (double)frames, (double)st.putAnew / (double)frames, (double)st.pairsPc / (double)asked, (unsigned long long)own, (unsigned long long)frames);
    /* the work, about as dense as the game's (one point in reach of a character): a few points move a frame */
    for (uint32_t n = 100; n <= 1600; n *= 2) {
        const float span = 500.0f * __builtin_sqrtf((float)n) * 0.886f;
        Stats shared = Stats(), each = Stats();
        uint64_t reach = 0, questions = 0;
        s_points = n;
        for (uint32_t i = 0; i < n; i++) { store32(array + 4 * i, next += 0x130); const float q = in(200, 800); s_sphere[i] = Sphere{in(-span, span), in(-span, span), 0.0f, q * q}; }
        for (int frame = 0; frame < 100; frame++) {
            for (uint32_t k = 0; k < n / 50; k++) s_sphere[rnd() % n].x += in(-10, 10);
            s_shared = putPoints(array, true, shared);
            const bool usual = s_shared;
            buildGrid(true, each);
            for (int q = 0; q < 17; q++) {
                static uint32_t out[kMaxPoints];
                const Vec place = _mm_setr_ps(in(-span, span), in(-span, span), 0.0f, 1.0f);
                s_shared = usual; const uint32_t a = gridInReach(place, true, out, shared); reach += a;
                s_shared = false; if (gridInReach(place, true, out, each) != a) wrong++;
                questions++;
            }
        }
        printf("  %4u points: %.2f in reach; the shared grid %.1f lanes a question and %.1f points put a frame, a grid made every frame %.1f tests and %.0f entries\n", n, (double)reach / (double)questions,
               (double)shared.pairsPc / (double)questions, (double)shared.putAnew / 100.0, (double)each.pairsPc / (double)questions, (double)each.cellEntries / 100.0);
    }
    /* how often a character chooses, by the frame rate: a third of them has a turn each frame */
    for (uint32_t fps : {20u, 30u, 48u, 60u, 72u, 90u, 120u, 144u, 240u}) {
        for (int tier = 0; tier < 2; tier++) {
            ai_target_grid_clock(1, tier);
            const uint32_t length = 1440 / fps;
            uint32_t now = 5000000 + fps * 100000, chosen = 0, worst = 0, last[90] = {};
            for (uint32_t frame = 0; frame < 20 * fps; frame++, now += length)
                for (uint32_t who = frame % 3; who < 90; who += 3) {
                    if (letsPass(0x02000000 + who * 0x2100, now)) continue;
                    if (last[who] && now - last[who] > worst) worst = now - last[who];
                    last[who] = now;
                    chosen++;
                }
            printf("  %3u frames a second, %s: %.1f choices a second each, longest wait %u ticks\n", fps, tier ? "in view    " : "every frame", chosen / 90.0 / 20.0, worst);
            const double most = tier ? 16.1 : fps;
            if (worst > (tier && 3 * length < 150u ? 150u : 3 * length) || chosen / 90.0 / 20.0 > most) wrong++;
        }
    }
    ai_target_grid_clock(0, 1);
    return wrong != 0 || !own || own * 2 > frames;
}
}
