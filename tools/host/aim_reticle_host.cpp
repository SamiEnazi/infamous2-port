/* Host test (no game) of natives/main/aim_reticle_math.h: the mark's step 0x2EB7CC (its arithmetic as read in the game's code)
 * with a stick held for the same time at 30, 60, 120, 144 and 300 frames a second, the game's way and the PC's.
 *   clang++ (Windows: --target=x86_64-w64-mingw32 --sysroot=C:/mingw64 -static) -std=gnu++20 -O2 -Inatives/main tools/host/aim_reticle_host.cpp -o <somewhere>/aim_reticle_host && <somewhere>/aim_reticle_host */
#include <math.h>
#include <stdio.h>
#include "aim_reticle_math.h"
using namespace game::reticle;

static int s_bad;
static void want(bool ok, const char* what, double got) { printf("  %-4s %s: %.4f\n", ok ? "ok" : "BAD", what, got); s_bad += !ok; }

struct Mark {
    float place = 0.0f, way = 0.0f;
    float low = -1.0f, high = 1.0f;
    void game(float dt, float wanted)                       /* 0x2EB914..0x2EB9D8, one axis */
    {
        float d = wanted - way;
        if (d * d > dt * dt) d = d > 0.0f ? dt : -dt;
        way += d;
        const float was = place;
        place = fmaxf(fminf(place + way, high), low);
        way = place - was;
    }
    void pc(float dt, float wanted)
    {
        const float share = shareOfStep(dt), was = place;
        game(dt, wanted);
        if (share < 1.0f) place = along(was, place, share);
    }
};

int main()
{
    const float kStick = 0.075f;                            /* the way a full stick asks for in a PS3 frame */
    const int kFps[] = {30, 60, 120, 144, 300};
    float ps3 = 0.0f;
    for (int fps : kFps) {
        printf("%d fps\n", fps);
        const float dt = 1.0f / (float)fps;
        Mark g, p;
        g.high = p.high = 1000.0f;                          /* no bounds: the plain speed */
        for (int f = 0; f < fps; f++) { g.game(dt, kStick); p.pc(dt, kStick); }
        if (fps == 30) { ps3 = g.place; want(p.place == g.place, "a second of full stick, the same as the game's", p.place); }
        want(fabsf(p.place - ps3) < 0.04f * ps3, "a second of full stick, PC", p.place);
        printf("       the game's own step: %.4f (%.1f times the PS3's)\n", g.place, g.place / ps3);

        Mark e;                                             /* to the edge and back */
        int reached = -1;
        bool inside = true;
        for (int f = 0; f < fps; f++) {
            e.pc(dt, kStick);
            if (reached < 0 && e.place > 0.98f) reached = f;
            inside = inside && e.place <= e.high;
        }
        want(inside, "held at the edge", e.place);
        const float seconds = (float)(reached + 1) * dt;
        want(reached >= 0 && seconds > 0.40f && seconds < 0.62f, "seconds to the edge", seconds);
        int back = 0;
        while (e.place > 0.5f && back < fps) { e.pc(dt, -kStick); back++; }
        want((float)back * dt < 0.40f, "seconds back from the edge to half", (float)back * dt);
        const float stood = e.place;
        for (int f = 0; f < fps; f++) e.pc(dt, 0.0f);
        want(fabsf(e.place - stood) < 0.2f && e.way == 0.0f, "stick let go: it stops after", fabsf(e.place - stood));
    }
    printf("frame times that are none\n");
    want(shareOfStep(NAN) == 1.0f, "NaN: the game's step", shareOfStep(NAN));
    want(shareOfStep(-1.0f) == 1.0f, "negative: the game's step", shareOfStep(-1.0f));
    want(shareOfStep(0.0f) == 0.0f, "zero: it stands", shareOfStep(0.0f));
    want(shareOfStep(INFINITY) == 1.0f && shareOfStep(5.0f) == 1.0f, "huge: the game's step", shareOfStep(5.0f));
    want(along(NAN, 0.5f, 0.1f) == 0.5f && along(INFINITY, 0.5f, 0.1f) == 0.5f, "an old place that is none: the game's", along(NAN, 0.5f, 0.1f));
    want(isnan(along(0.0f, NAN, 0.1f)), "the game's own nonsense stays its own", 0.0);
    printf(s_bad ? "%d BAD\n" : "all ok\n", s_bad);
    return s_bad != 0;
}
