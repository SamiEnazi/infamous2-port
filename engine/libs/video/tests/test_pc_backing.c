/* pc_backing.h: which flat walls are drawn a little farther away. A small object in a made-up memory: a wall, a door in front of it, a
 * frame round both (GitHub issue 210), a picture on a wall, things that turn away.
 *   clang -std=gnu17 -O1 -I engine/libs/video engine/libs/video/tests/test_pc_backing.c -o t.exe && t.exe */
#include "../pc_backing.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static uint8_t mem[1u << 20];
static uint32_t top;
static int bad, checks;
uint32_t cellGcmResolveLocated(int local, uint32_t offset) { (void)local; return offset; }
static const uint8_t* get(void* user, uint32_t ea, uint32_t n) { (void)user; return ea >= 16 && ea + n <= sizeof mem && ea + n > ea ? mem + ea : NULL; }
static void w32(uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(mem + a, &v, 4); }
static void w16(uint32_t a, uint32_t v) { mem[a] = (uint8_t)(v >> 8); mem[a + 1] = (uint8_t)v; }
static void wf(uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); w32(a, u); }
static uint32_t take(uint32_t n) { const uint32_t a = top; top = (top + n + 15u) & ~15u; return a; }

enum { HDR = 0x100, MODEL = 0x200, TABLE = 0x400 };
static uint32_t n_ent;
static void begin(void) { memset(mem, 0, sizeof mem); top = 0x2000; n_ent = 0; w32(HDR + 0x30, MODEL); w32(HDR + 0x54, TABLE); }
/* a part: rectangles {axis 0 place, y0, y1, z0, z1, turn}; `place` = the entry's matrix, type 1 = 16-bit, 2 = floats */
typedef struct { float x, y0, y1, z0, z1; int turn; } quad;
static uint32_t part(const quad* q, uint32_t n, uint32_t type, uint32_t place, uint32_t flags)
{
    const float S = 1000.0f; const uint32_t rec = take(0xB0), v = take(n * 48u), x = take(n * 12u);
    float lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f };
    for (uint32_t i = 0; i < n; i++) {
        const float c[4][3] = { { q[i].x, q[i].y0, q[i].z0 }, { q[i].x, q[i].y1, q[i].z0 }, { q[i].x, q[i].y1, q[i].z1 }, { q[i].x, q[i].y0, q[i].z1 } };
        for (uint32_t k = 0; k < 4; k++) for (uint32_t d = 0; d < 3; d++) {
            if (c[k][d] < lo[d]) lo[d] = c[k][d];
            if (c[k][d] > hi[d]) hi[d] = c[k][d];
            if (type == 2u) wf(v + (4u * i + k) * 12u + 4u * d, c[k][d] / S);
            else w16(v + (4u * i + k) * 6u + 2u * d, (uint32_t)(int32_t)(c[k][d] / S * 32767.0f + (c[k][d] < 0 ? -0.5f : 0.5f)) & 0xFFFFu);
        }
        static const uint32_t a[2][6] = { { 0, 1, 2, 0, 2, 3 }, { 0, 2, 1, 0, 3, 2 } };
        for (uint32_t k = 0; k < 6; k++) w16(x + (6u * i + k) * 2u, 4u * i + a[q[i].turn < 0][k]);
    }
    for (uint32_t d = 0; d < 3; d++) { if (hi[d] - lo[d] < 1.0f) { lo[d] -= 0.5f; hi[d] += 0.5f; } wf(rec + 0x10 + 4 * d, lo[d] / S); wf(rec + 0x1C + 4 * d, hi[d] / S); }
    w16(rec + 4, 2u * n); wf(rec + 0x34, S); w32(rec + 0x38, v); w32(rec + 0x44, x); w32(rec + 0x48, 4u * n); w32(rec + 0x4C, type);
    const uint32_t e = TABLE + 16u * n_ent++;
    mem[e] = (uint8_t)flags; w32(e + 4, rec); w16(e + 8, place); w32(MODEL + 4, n_ent);
    return e;
}
static void is(const char* what, uint32_t e, uint32_t want)
{
    const uint32_t v = pc_backing_of(get, NULL, HDR, e);
    checks++;
    if (v != want) { bad++; printf("FAIL %s: %u, want %u\n", what, v, want); }
}
/* pictures on walls: a class as the game has it, then spoiled ones */
static void put32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void putf(uint8_t* p, float f) { uint32_t v; memcpy(&v, &f, 4); put32(p, v); }
static uint32_t cls(float x, float y, float z, float w, uint32_t block)
{
    uint8_t c[0x3C] = { 0 };
    putf(c + 0x20, x); putf(c + 0x24, y); putf(c + 0x28, z); putf(c + 0x2C, w); put32(c + 0x38, block);
    return (uint32_t)pc_backing_is_picture(c, 0x4840FB00u);
}
/* the depth a corner gets: away units from the camera, seen through the game's matrix (near 10) with a depth offset, 32-bit, no
 * fused steps; the corner stands x and y beside the middle, as the matrices' sums take it */
static float depth(float x, float y, float away, float offset)
{
    const float dx = 0.61f, dy = 0.53f, dz = 0.5888f;               /* the way the camera looks */
    volatile float w = x * dx, z = x * (dx + offset * dx);
    w = w + y * dy; z = z + y * (dy + offset * dy);
    w = w + away * dz; z = z + away * (dz + offset * dz);
    z = z + -20.0f;
    volatile float d = z * 0.5f, h = w * 0.5f; d = d + h;
    return d / w;
}
static void yes(const char* what, int ok) { checks++; if (!ok) { bad++; printf("FAIL %s\n", what); } }
static void pictures(void)
{
    const float o = -2e-7f; float nan; { const uint32_t v = 0x7FC00000u; memcpy(&nan, &v, 4); }
    yes("a class of pictures", cls(o, o, o, o, 0x4840FB00u));
    yes("a class without an offset", !cls(0, 0, 0, 0, 0x4840FB00u));
    yes("no class at all: it points elsewhere", !cls(o, o, o, o, 0x4840FB04u));
    yes("four different numbers", !cls(o, o, 1.0f, o, 0x4840FB00u));
    yes("an offset away from the camera", !cls(-o, -o, -o, -o, 0x4840FB00u));
    yes("a large number", !cls(-1.0f, -1.0f, -1.0f, -1.0f, 0x4840FB00u));
    yes("no number", !cls(nan, nan, nan, nan, 0x4840FB00u));
    /* a sheet 0.2 units in front of its plate, 40 to 360 m away: never closer than 2 depth steps, and never pulled out far */
    srand(3);
    float least[2] = { 1e9f, 1e9f }, most = 0.0f;
    for (uint32_t i = 0; i < 400000u; i++) {
        const float x = (float)(rand() % 60000 - 30000) * 0.1f, y = (float)(rand() % 60000 - 30000) * 0.1f, away = 4000.0f / 0.5888f + (float)(rand() % 32000) * 1.6f;
        const float l = sqrtf(x * x + y * y + away * away), n = (l - 0.2f) / l, s = pc_backing_picture_scale(l);
        if (x * 0.61f + y * 0.53f + away * 0.5888f < 3000.0f) continue;
        const float plate = depth(x, y, away, 0.0f), game = depth(x * n, y * n, away * n, o), ours = depth(x * n * s, y * n * s, away * n * s, o);
        const float g = (plate - game) * 16777216.0f, u = (plate - ours) * 16777216.0f;
        if (g < least[0]) least[0] = g;
        if (u < least[1]) least[1] = u;
        if (l * (1.0f - s) > most) most = l * (1.0f - s);
    }
    printf("a sheet 0.2 in front: at least %.0f steps with the game's offset, %.0f with ours; pulled out by up to %.0f units\n", (double)least[0], (double)least[1], (double)most);
    yes("the game's own offset is not enough", least[0] < 1.0f);
    yes("ours is", least[1] >= 2.0f);
    yes("a picture stays at its wall", most < 75.0f);
    yes("next to the camera nothing changes", pc_backing_picture_scale(100.0f) > 0.999998f && pc_backing_picture_scale(0.0f) == 1.0f && pc_backing_picture_scale(1e6f) > 0.98f);
}
int main(void)
{
    pictures();
    enum { PLUS = PC_BACKING_PLUS, MINUS = PC_BACKING_MINUS, TURN = PC_BACKING_TURN };
    for (uint32_t type = 1; type <= 2; type++) {
        /* the freight car: wall, ribbed door 1.33 in front, a frame that reaches through the wall's plane beside and behind */
        const quad wall = { -5.23f, -387, 389, -212, 210, 1 }, door = { -3.9f, -376, 376, -171, 170, 1 };
        const quad frame[4] = { { 11, -390, -380, -213, 212, 1 }, { -9.5f, -390, 390, -213, 212, -1 }, { 2, -390, 390, 190, 212, 1 }, { 3, -390, 390, -212, -190, 1 } };
        begin(); uint32_t w = part(&wall, 1, type, 7, 0x10), d = part(&door, 1, type, 7, 0); part(frame, 4, type, 7, 0);
        is("the car's wall", w, PLUS | TURN); is("its door (the wall is behind it: only from behind, where neither is drawn)", d, MINUS | TURN);
        begin(); part(frame, 4, type, 7, 0); part(&door, 1, type, 7, 0); w = part(&wall, 1, type, 7, 0);
        is("the order does not matter", w, PLUS | TURN);
        begin(); w = part(&wall, 1, type, 7, 0); part(&door, 1, type, 8, 0); is("a door of another place", w, 0);
        begin(); w = part(&wall, 1, type, 7, 0); part(&door, 1, type, 7, 8); is("a hidden door", w, 0);
        /* seen from the other side */
        quad w2 = wall, d2 = door; w2.x = 5.23f; d2.x = 3.9f; w2.turn = d2.turn = -1;
        begin(); w = part(&w2, 1, type, 7, 0); part(&d2, 1, type, 7, 0); is("the car's other side", w, MINUS);
        /* a door that turns its back: not drawn from there */
        quad back = door; back.turn = -1;
        begin(); w = part(&wall, 1, type, 7, 0); part(&back, 1, type, 7, 0); is("a door that turns away", w, 0);
        /* a picture on a wall, with and without glass in front */
        const quad big = { 0, -900, 900, -900, 900, 1 }, pic = { 0.6f, -50, 50, -50, 50, 1 }, glass = { 1.6f, -50, 50, -50, 50, 1 }, flush = { 0.05f, -50, 50, -50, 50, 1 };
        begin(); w = part(&big, 1, type, 7, 0); uint32_t p = part(&pic, 1, type, 7, 0); is("a picture on a wall", p, MINUS | TURN); is("the wall behind a small picture", w, 0);
        begin(); part(&big, 1, type, 7, 0); p = part(&pic, 1, type, 7, 0); part(&glass, 1, type, 7, 0); is("a picture between wall and glass", p, 0);
        begin(); part(&big, 1, type, 7, 0); p = part(&flush, 1, type, 7, 0); part(&glass, 1, type, 7, 0); is("a picture in the wall's plane", p, 0);
        /* far off, nothing round it, seen from both sides */
        quad far_door = door; far_door.x = 4.0f;
        begin(); w = part(&wall, 1, type, 7, 0); part(&far_door, 1, type, 7, 0); is("a door 9 units off", w, 0);
        begin(); w = part(&wall, 1, type, 7, 0); is("alone", w, 0);
        const quad both[2] = { wall, { wall.x, wall.y0, wall.y1, wall.z0, wall.z1, -1 } };
        begin(); w = part(both, 2, type, 7, 0); part(&door, 1, type, 7, 0); is("a wall that shows both ways", w, 0);
    }
    /* what may be read half written: anything goes, nothing outside the memory (get says no) and no answer from numbers that are none */
    const quad wall = { -5.23f, -387, 389, -212, 210, 1 }, door = { -3.9f, -376, 376, -171, 170, 1 };
    srand(1);
    uint32_t some = 0;
    for (uint32_t r = 0; r < 200000; r++) {
        begin(); const uint32_t w = part(&wall, 1, 1, 7, 0); part(&door, 1, 1, 7, 0);
        for (uint32_t k = 0; k < 1u + r % 4u; k++) { const uint32_t at = rand() % 3 ? 0x2000u + (uint32_t)rand() % (top - 0x2000u) : 0x100u + (uint32_t)rand() % 0x340u; mem[at] = (uint8_t)rand(); }
        some += pc_backing_of(get, NULL, HDR, w) != 0;
    }
    checks++;
    printf("%d checks, %d failed; %u of 200000 spoiled objects still a wall\n", checks, bad, some);
    return bad != 0;
}
