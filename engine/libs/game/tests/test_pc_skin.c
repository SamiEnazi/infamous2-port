/* test_pc_skin.c -- the characters' poses (../pc_skin_core.h) on the host: no game, no GPU, runs in a second.
 *     clang -O2 -Wall test_pc_skin.c -o test_pc_skin && ./test_pc_skin        (or gcc; MSVC's cl has no __atomic)
 * It plays characters at every rate, with teleports, body changes, gaps and a pool too small for them, and checks each
 * frame what a draw would read: a place holds the pose it is meant to, no place is given away while a frame that named it
 * may still be read, what is shown moves without steps, and the numbers are always finite and 0..1. */
#include <math.h>
#include <stdio.h>
#include "../pc_skin_core.h"

static int s_pass, s_fail;
#define OK(c, ...) do { if (c) s_pass++; else { s_fail++; if (s_fail < 30) { printf("[FAIL] line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static uint32_t s_rng = 12345;
static uint32_t rnd(uint32_t n) { s_rng = s_rng * 1664525u + 1013904223u; return (s_rng >> 8) % n; }

/* the buffer: per unit, which pose is there (its x position; one number stands for all matrices) */
#define UNITS 65536u
static float    s_x[UNITS];
static uint64_t s_named[UNITS];                    /* the last frame whose draws name this unit, + 1 */
static uint32_t s_save_ok = 1, s_saved;
static psk_pool s_p;

static int save(void* ctx, const psk_char* t, const psk_in* in)
{
    (void)in;
    const uint32_t u = t->cur - 1u;
    if (s_p.pose[u].state == PSK_EMPTY) {
        if (!s_save_ok) return 0;
        s_x[u] = *(const float*)ctx; s_p.pose[u].state = PSK_READY; s_saved++;
    }
    return s_p.pose[u].state == PSK_READY;
}
static psk_in input(uint32_t model, uint32_t bones, float x, uint32_t upd, uint32_t tick, int every, float a)
{
    psk_in in;
    memset(&in, 0, sizeof in);
    in.model = model; in.body = 0x1000u + bones; in.bones = bones; in.ea = 0x100000u + (upd & 1u) * 0x4000u; in.slot = upd & 1u;
    in.serial = upd; in.tick = tick; in.mark = upd * 77ull;
    in.root[0][0] = in.root[1][1] = in.root[2][2] = 1.0f; in.root[3][0] = x;
    in.known = 1; in.every = every; in.updates = upd; in.alpha = a;
    return in;
}

/* one character walking at 5 m/s, posed every `rate` frames, drawn at 60: the shown place must be the straight walk, one
 * update late */
static void walk(uint32_t rate)
{
    psk_pool_init(&s_p, 1u << 20);
    psk_char t; memset(&t, 0, sizeof t);
    const float v = 500.0f / 60.0f;
    float shown = 0, last_x = 0; int why, blends = 0, news = 0;
    for (uint32_t f = 0; f < 600; f++) {
        const uint32_t upd = f / rate + 1u;
        const float x = (float)((upd - 1u) * rate) * v;
        const psk_in in = input(16, 165, x, upd, 1000u + (upd - 1u) * rate * 24u, rate == 1, rate == 1 ? 1.0f : (float)(f % rate) / (float)rate);
        const int r = psk_step(&s_p, &t, &in, f + 1u, f, save, &last_x, &why);
        OK(!(r & PSK_NOROOM), "room");
        if (r & PSK_NEW) { news++; s_x[t.cur - 1u] = x; s_p.pose[t.cur - 1u].state = PSK_READY; last_x = x; }
        const float now = t.prev ? s_x[t.prev - 1u] + (s_x[t.cur - 1u] - s_x[t.prev - 1u]) * t.w : s_x[t.cur - 1u];
        if (f > 2 * rate) OK(fabsf((now - shown) - v) < 1e-2f, "rate %u frame %u: a step of %g cm, not %g", rate, f, now - shown, v);
        if (f > 2 * rate) {   /* the motion vectors' poses give exactly the last frame's place */
            OK(t.lcur != 0, "history");
            const float l = t.lcur ? (t.lprev ? s_x[t.lprev - 1u] + (s_x[t.lcur - 1u] - s_x[t.lprev - 1u]) * t.lw : s_x[t.lcur - 1u]) : 0;
            OK(fabsf(l - shown) < 1e-3f, "rate %u frame %u: last frame at %g, the vectors say %g", rate, f, shown, l);
        }
        shown = now; blends += (r & PSK_BLEND) != 0;
    }
    OK(news == (int)((600 + rate - 1) / rate), "rate %u: %d poses", rate, news);
    OK(rate == 1 ? !blends : blends > 0, "rate %u: %d blends", rate, blends);
    printf("  posed every %u frames: %d poses copied, %d frames blended of 600\n", rate, news, blends);
}

static void cuts(void)
{
    psk_pool_init(&s_p, 1u << 20);
    float dummy = 0; int why, r;
    psk_char t; memset(&t, 0, sizeof t);
#define STEP(in, f) (r = psk_step(&s_p, &t, &(in), f, f, save, &dummy, &why), (r & PSK_NEW) ? (void)(s_p.pose[t.cur - 1u].state = PSK_READY) : (void)0)
    psk_in in = input(16, 100, 0, 1, 1000, 0, 0.5f); STEP(in, 1);
    OK(why == PSK_S_FIRST && !(r & PSK_BLEND) && t.w == 1.0f && !t.lcur, "first sight: no blend, no history");
    in = input(16, 100, 10, 2, 1048, 0, 0.5f); STEP(in, 2);
    OK((r & PSK_BLEND) && t.w == 0.5f && t.lcur, "a step: blended");
    in = input(16, 100, 5000, 3, 1096, 0, 0.5f); STEP(in, 3);
    OK(why == PSK_S_FAR && !(r & PSK_BLEND) && !t.prev && !t.lcur, "teleport: no blend, no history");
    in = input(16, 100, 5010, 4, 1144, 0, 0.5f); STEP(in, 4); OK(r & PSK_BLEND, "after it: blended again");
    in = input(16, 100, 5020, 5, 1192, 0, 0.5f); in.root[0][0] = 0; in.root[0][2] = 1; in.root[2][2] = 0; in.root[2][0] = -1; STEP(in, 5);
    OK(why == PSK_S_TURN && !(r & PSK_BLEND), "a quarter turn at once: no blend");
    in = input(16, 90, 5030, 6, 1240, 0, 0.5f); STEP(in, 6); OK(why == PSK_S_BODY && !(r & PSK_BLEND) && !t.lcur, "another body: no blend");
    in = input(16, 90, 5040, 7, 1288, 0, 0.5f); in.driven = 1; STEP(in, 7); OK(why == PSK_S_DRIVEN && !(r & PSK_BLEND), "driven by something else: no blend");
    in = input(16, 90, 5050, 8, 1336, 0, 0.5f); in.driven = 1; STEP(in, 8); OK(r & PSK_BLEND, "while driven: blended");
    in = input(16, 90, 5080, 15, 1500, 0, 0.5f); in.driven = 1; STEP(in, 40); OK(why == PSK_S_GAP && !(r & PSK_BLEND) && !t.lcur, "not drawn for a while: no blend");
    in = input(16, 90, 5090, 16, 1748, 0, NAN); in.driven = 1; STEP(in, 41); OK(t.w == 1.0f && !(r & PSK_BLEND), "a number that is not one: the last pose");
    in = input(16, 90, 5100, 17, 1796, 0, -3.0f); in.driven = 1; STEP(in, 42); OK(t.w == 0.0f, "below 0: 0");
    in = input(16, 90, 5110, 18, 1844, 0, INFINITY); in.driven = 1; STEP(in, 43); OK(t.w == 1.0f, "above 1: 1");
    in = input(16, 90, NAN, 19, 1892, 0, 0.5f); in.driven = 1; STEP(in, 44); OK(why == PSK_S_FAR && !(r & PSK_BLEND), "a place that is not finite: no blend");
    in = input(16, 90, 5130, 20, 1940, 0, 0.5f); in.driven = 1; STEP(in, 45); OK(why == PSK_S_FAR && !(r & PSK_BLEND), "back from it: no blend");
    in = input(16, 90, 5140, 21, 1988, 1, 1.0f); in.driven = 1; STEP(in, 46); OK(!t.prev && t.w == 1.0f, "every frame: one pose");
    in = input(16, 90, 5150, 22, 2036, 0, 0.25f); in.driven = 1; STEP(in, 47); OK((r & PSK_BLEND) && t.w == 0.25f, "every frame -> world: from the pose it showed");
    /* an update that left the pose alone must not run over the same step again */
    in = input(16, 90, 5150, 22, 2036, 0, 0.25f); in.driven = 1; in.updates = 23; STEP(in, 48);
    OK(!(r & PSK_NEW) && !t.prev && t.w == 1.0f, "an update without a new pose: stands on the last one");
    /* and its pose comes a frame later */
    { const uint32_t was = t.cur; in = input(16, 90, 5155, 22, 2060, 0, 0.5f); in.driven = 1; in.updates = 23; in.mark = 5; STEP(in, 49);
      OK((r & PSK_NEW) && (r & PSK_BLEND) && t.prev == was && t.lcur == was, "an update's pose, a frame late: from the one it stood on"); }
    /* moved after its pose, without an update: the pose before stays */
    in = input(16, 90, 5160, 24, 2084, 0, 0.5f); in.driven = 1; STEP(in, 50); const uint32_t before = t.prev;
    in.mark ^= 1; in.root[3][0] += 1; STEP(in, 51); OK((r & PSK_NEW) && (r & PSK_BLEND) && t.prev == before, "moved without an update: same pose before");
    /* nobody copied the last pose and the game wrote over it */
    in = input(16, 90, 5170, 25, 2132, 0, 0.5f); in.driven = 1; r = psk_step(&s_p, &t, &in, 52, 52, save, &dummy, &why);   /* (not copied) */
    s_save_ok = 0; in = input(16, 90, 5180, 26, 2180, 0, 0.5f); in.driven = 1; STEP(in, 53);
    OK(why == PSK_S_LOST && !(r & PSK_BLEND) && !t.prev, "a pose nobody kept: no blend"); s_save_ok = 1;
}

/* pc_blend's offset: with one pose as well as between two; last frame's stays for the motion vectors; nonsense is none */
static void moved(void)
{
    psk_pool_init(&s_p, 1u << 20);
    float dummy = 0; int why, r;
    psk_char t; memset(&t, 0, sizeof t);
    psk_in in = input(16, 100, 0, 1, 1000, 0, 0.5f); in.move[1] = 7.0f; STEP(in, 1);
    OK(t.move[1] == 7.0f && t.lmove[1] == 0.0f && !t.lcur, "the first frame's offset");
    in = input(16, 100, 10, 2, 1048, 0, 0.5f); in.move[1] = 5.0f; STEP(in, 2);
    OK((r & PSK_BLEND) && t.move[1] == 5.0f && t.lmove[1] == 7.0f && t.lcur, "last frame's offset");
    in = input(16, 100, 20, 3, 1096, 1, 1.0f); in.move[0] = NAN; in.move[2] = 1e9f; STEP(in, 3);
    OK(t.move[0] == 0.0f && t.move[1] == 0.0f && t.move[2] == 0.0f && t.lmove[1] == 5.0f, "an offset that is none");
    (void)r; (void)why;
}

/* pc_blend.c goes on blending what a character holds while the character is out of sight, and decides what a jump is */
static void joins(void)
{
    psk_pool_init(&s_p, 1u << 20);
    float dummy = -1; int why, r; const uint32_t saved = s_saved;
    psk_char t; memset(&t, 0, sizeof t);
#define OLD(in) ((in).follows = 1, (in).old_ea = (in).ea ^ 0x4000u, (in).old_serial = (in).serial - 1u, (in).old_tick = (in).tick - 48u)
    psk_in in = input(16, 100, 0, 5, 5000, 0, 0.5f); OLD(in); STEP(in, 1);
    OK((r & PSK_BLEND) && (r & PSK_NEW) && t.prev && !t.lcur && why == PSK_S_NONE && s_saved == saved + 1, "first seen between two updates: from the game's other pose");
    in = input(16, 100, 10, 6, 5048, 0, 0.5f); OLD(in); STEP(in, 2);
    OK((r & PSK_BLEND) && t.lcur && t.lprev && s_saved == saved + 1, "and on from there");
    in = input(16, 100, 300, 15, 5480, 0, 0.25f); OLD(in); STEP(in, 60);
    OK((r & PSK_BLEND) && t.w == 0.25f && !t.lcur && s_saved == saved + 2, "seen again after nine updates: the same");
    in = input(16, 100, 600, 25, 6000, 0, 1.0f); OLD(in); STEP(in, 100); OK(!(r & PSK_BLEND) && s_saved == saved + 2, "nothing is blending: nor is it");
    in = input(16, 100, 610, 45, 7000, 0, 0.5f); OLD(in); in.old_tick -= 400; STEP(in, 200); OK(why == PSK_S_GAP && !(r & PSK_BLEND), "the other pose is too old");
    in = input(16, 100, 610, 65, 8000, 0, 0.5f); OLD(in); in.old_tick = in.tick + 48; STEP(in, 300); OK(why == PSK_S_GAP && !(r & PSK_BLEND), "or a newer one");
    in = input(16, 100, 610, 85, 9000, 0, 0.5f); OLD(in); in.old_ea = 0; STEP(in, 400); OK(why == PSK_S_GAP && !(r & PSK_BLEND), "or none");
    s_save_ok = 0; in = input(16, 100, 610, 105, 9900, 0, 0.5f); OLD(in); STEP(in, 500); s_save_ok = 1;
    OK(why == PSK_S_LOST && !(r & PSK_BLEND) && !t.prev, "or it cannot be copied");
    /* its word on jumps */
    in = input(16, 100, 620, 106, 9948, 0, 0.5f); OLD(in); STEP(in, 501); OK(r & PSK_BLEND, "a step");
    in = input(16, 100, 1500, 107, 9996, 0, 0.5f); OLD(in); STEP(in, 502); OK((r & PSK_BLEND) && t.lcur, "far, but what it holds is blended: so is it");
    in = input(16, 100, 9000, 108, 10044, 0, 1.0f); OLD(in); STEP(in, 503); OK(why == PSK_S_FAR && !(r & PSK_BLEND) && !t.lcur, "far and nothing is blended: put there");
#undef OLD
}

/* the shared rule (pc_blend.h) */
static void rule(void)
{
    float a[4][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } }, b[4][4];
#define B(x) (memcpy(b, a, sizeof b), b[3][0] = (x))
    B(299.0f); OK(pcb_put_there(a, b, 1.0f / 30.0f) == PCB_GOES_ON, "3 m in 1/30 s");
    B(301.0f); OK(pcb_put_there(a, b, 1.0f / 30.0f) == PCB_FAR, "a bit more");
    B(99.0f); OK(pcb_put_there(a, b, -5.0f) == PCB_GOES_ON && pcb_put_there(a, b, 0.0f) == PCB_GOES_ON, "no time");
    B(0.0f); OK(pcb_put_there(a, b, 0.26f) == PCB_LATE && pcb_put_there(a, b, NAN) == PCB_LATE, "late");
    for (int d = 0; d < 180; d++) {
        B(0.0f); const float c = cosf((float)d * 0.0174532925f), s = sinf((float)d * 0.0174532925f);
        b[0][0] = 3 * c; b[0][2] = 3 * s; b[2][0] = -3 * s; b[2][2] = 3 * c; b[1][1] = 3;
        if (d != 60) OK(pcb_put_there(a, b, 0.03f) == (d < 60 ? PCB_GOES_ON : PCB_TURNED), "%d degrees", d);
    }
    for (int k = 0; k < 16; k++) if (k % 4 != 3) { B(0.0f); b[k / 4][k % 4] = NAN; OK(pcb_put_there(a, b, 0.03f) != PCB_GOES_ON && pcb_put_there(b, a, 0.03f) != PCB_GOES_ON, "NaN at %d", k); }
    OK(pcb_share(NAN) == 1.0f && pcb_share(-1.0f) == 0.0f && pcb_share(INFINITY) == 1.0f && pcb_share(0.9996f) == 1.0f && pcb_share(0.5f) == 0.5f && pcb_share(0.0f) == 0.0f, "the share");
#undef B
}

/* many characters, a pool from ample to far too small; frames are finished 2..8 behind */
static void crowd(uint32_t kb, uint32_t nch)
{
    static psk_char t[512];
    static uint32_t bones[512], rate[512];
    static float x[512], old[512];
    memset(t, 0, sizeof t); memset(s_named, 0, sizeof s_named);
    psk_pool_init(&s_p, kb << 10);
    uint32_t noroom = 0, blends = 0, done = 0;
    for (uint32_t i = 0; i < nch; i++) { bones[i] = 1u + rnd(i % 50u ? 220u : 1365u); rate[i] = 1u << rnd(4); }
    for (uint32_t f = 1; f < 3000; f++) {
        const uint32_t lag = 2u + rnd(7);
        if (f > lag && f - lag > done) done = f - lag;   /* frames 1 .. done are finished */
        for (uint32_t i = 0; i < nch; i++) {
            if (rnd(40) == 0) continue;            /* out of sight this frame */
            if (rnd(500) == 0) bones[i] = 1u + rnd(220);
            const uint32_t upd = (f + i) / rate[i] + 1u;
            x[i] = (float)upd * 3.0f + (rnd(300) == 0 ? 9000.0f : 0.0f);
            const psk_in in = input(16u * i, bones[i], x[i], upd, f * 24u, rate[i] == 1, (float)((f + i) % rate[i]) / (float)rate[i]);
            int why;
            const int r = psk_step(&s_p, &t[i], &in, f, done, save, &old[i], &why);
            if (r & PSK_NOROOM) { noroom++; OK(!t[i].cur && !t[i].prev, "no room: holds nothing"); continue; }
            OK(t[i].w >= 0.0f && t[i].w <= 1.0f, "0..1");
            if (r & PSK_NEW) {                     /* the place: no frame that may still be read names it */
                const uint32_t u = t[i].cur - 1u, k = psk_units(bones[i]);
                for (uint32_t q = u; q < u + k; q++) OK(s_named[q] <= (uint64_t)done, "frame %u: unit %u given away, named in frame %llu, finished %u", f, q, (unsigned long long)s_named[q], done);
                if (rnd(10)) { s_p.pose[u].state = PSK_READY; s_x[u] = x[i]; }   /* (else nobody asked for it) */
                old[i] = x[i];
            }
            if (r & PSK_BLEND) { blends++; OK(s_p.pose[t[i].prev - 1u].state == PSK_READY, "the pose before is there"); }
            const uint32_t names[4] = { t[i].cur, (r & PSK_BLEND) ? t[i].prev : 0u, t[i].lcur, t[i].lprev };
            for (int q = 0; q < 4; q++) if (names[q]) for (uint32_t u = 0; u < psk_units(bones[i]); u++) s_named[names[q] - 1u + u] = f;
        }
    }
    for (uint32_t i = 0; i < nch; i++) psk_forget(&s_p, &t[i], done);
    (void)psk_get(&s_p, 0, done + 100u);
    OK(s_p.live == 0, "all given back: %u units left", s_p.live);
    for (uint32_t i = 0; i < s_p.npages; i++) OK(!s_p.page[i].k && !s_p.page[i].map[0] && !s_p.page[i].map[1], "page %u empty", i);
    printf("  %u characters in %u KB: at most %u KB used, %u draws without room, %u blended\n", nch, kb, s_p.live_max, noroom, blends);
    OK(kb < 24576u || nch > 150u || !noroom, "%u KB are enough for %u", kb, nch);
}

int main(void)
{
    walk(1); walk(2); walk(4); walk(8);
    cuts(); moved(); joins(); rule();
    crowd(24576, 60); crowd(24576, 150); crowd(24576, 300); crowd(1024, 200); crowd(128, 30);
    printf("%d checks passed, %d failed\n", s_pass, s_fail);
    return s_fail != 0;
}
