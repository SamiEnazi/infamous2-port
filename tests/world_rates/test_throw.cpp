/* A thrown car at 30, 60, 120 and 300 frames a second: the port's own physics step, piles and solver (natives/main/pc_physics_*.cpp)
 * with a box as large and heavy as a car that flies, tumbles, bounces, slides and comes to rest on a floor.
 * The made-up world is tests/pc_physics/test_world.cpp's. What it leaves out is made here the way the game does it:
 *   - turning; and v' = v + a dt, place += (v + v') dt / 2 (0x4A6BC4, 0x4A69D0);
 *   - a push of the rest pass moves half a step too (0x295BF0), one of the impact pass is speed only (0x2960D0), one out of
 *     what it is too deep in is place only (0x2963B8);
 *   - a rest contact's points move with the body (0x4B1CDC), its speeds are those of the points (0x4B1B04).
 * A tumbling box is chaotic: one car ends somewhere else at every rate. So: the flight of every car, and the means of all of them.
 * tests/world_rates/run_tests.py builds and runs it. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <map>
#include <string>
#include <vector>
#include "../../natives/main/pc_physics.h"
#define call world_call
#define main world_main
#include "../pc_physics/test_world.cpp"
#undef main
#undef call

static const float kG = 980.0f;
struct Car { size_t box; float q[4], half[3]; double touched, top, rest; int hits; bool flying; };
static std::vector<Car> s_cars;
static Car* carOfNode(Addr node) { for (Car& c : s_cars) if (s_boxes[c.box].node == node) return &c; return 0; }
static Car* carOfBody(Addr body) { for (Car& c : s_cars) if (s_boxes[c.box].body == body) return &c; return 0; }

/* the rows of the node's matrix: where its own x, y, z point; and the box around it */
static void pose(Car& c)
{
    Box& b = s_boxes[c.box];
    float l = 0;
    for (float v : c.q) l += v * v;
    l = 1.0f / sqrtf(l);
    for (float& v : c.q) v *= l;
    const float x = c.q[0], y = c.q[1], z = c.q[2], w = c.q[3];
    const float r[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)}, {2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)}, {2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)}};
    for (int i = 0; i < 3; i++) put(b.node + 0xB0 + 16 * i, r[i][0], r[i][1], r[i][2]);
    for (int k = 0; k < 3; k++) b.half[k] = fabsf(r[0][k]) * c.half[0] + fabsf(r[1][k]) * c.half[1] + fabsf(r[2][k]) * c.half[2];
}
static void turnBy(Car& c, float x, float y, float z)      /* 0x4EFB24: a turn as an axis times an angle, in the world */
{
    const float a = sqrtf(x * x + y * y + z * z), s = a > 1e-9f ? sinf(0.5f * a) / a : 0.5f, w = cosf(0.5f * a);
    const float p[4] = {x * s, y * s, z * s, w}, q[4] = {c.q[0], c.q[1], c.q[2], c.q[3]};
    c.q[0] = p[3] * q[0] + p[0] * q[3] + p[1] * q[2] - p[2] * q[1];
    c.q[1] = p[3] * q[1] + p[1] * q[3] + p[2] * q[0] - p[0] * q[2];
    c.q[2] = p[3] * q[2] + p[2] * q[3] + p[0] * q[1] - p[1] * q[0];
    c.q[3] = p[3] * q[3] - p[0] * q[0] - p[1] * q[1] - p[2] * q[2];
}
static void corner(const Car& c, int k, float out[3])
{
    const Box& b = s_boxes[c.box];
    for (int i = 0; i < 3; i++) {
        out[i] = get(b.node + 0x90, i);
        for (int a = 0; a < 3; a++) out[i] += (k >> a & 1 ? 1.0f : -1.0f) * c.half[a] * get(b.node + 0xB0 + 16 * a, i);
    }
}
static void speedAt(const Box& b, const float p[3], float out[3])
{
    const float r[3] = {p[0] - get(b.node + 0x90, 0), p[1] - get(b.node + 0x90, 1), p[2] - get(b.node + 0x90, 2)};
    const float w[3] = {get(b.motion + 0x20, 0), get(b.motion + 0x20, 1), get(b.motion + 0x20, 2)};
    for (int i = 0; i < 3; i++) out[i] = get(b.motion + 0x10, i) + w[(i + 1) % 3] * r[(i + 2) % 3] - w[(i + 2) % 3] * r[(i + 1) % 3];
}
/* job 213 for a box above a wide floor: its corners that are in it (hull_hull: "corners inside") */
static void carNarrow(pc_narrow* q)
{
    const Addr body = __builtin_bswap32(*(const uint32_t*)(q->record + 0x40));
    q->touchedCount = 0; q->count = 0; q->status = 0; q->declined = 0;
    q->stamp = look(body, 0);
    Car* const c = carOfBody(body);
    if (!c) return;
    const Box &me = s_boxes[c->box], &floor = s_boxes[0];
    if (get(me.node + 0x90, 2) - me.half[2] > 0) return;
    if (q->touched && q->touchedRoom) q->touched[0] = floor.shape;
    q->touchedCount = 1;
    uint8_t out[8 * 256];
    uint32_t used = 0;
    for (int k = 0; k < 8; k++) {
        float p[3], v[3];
        corner(*c, k, p);
        if (!(p[2] < 0)) continue;
        speedAt(me, p, v);
        uint8_t* const r = out + 256 * used++;
        memset(r, 0, 256);
        be(r, me.shape); be(r + 8, me.node); be(r + 0xC, me.node); be(r + 0x50, floor.shape); be(r + 0x58, floor.node); be(r + 0x5C, floor.node);
        for (int i = 0; i < 3; i++) {
            bef(r + 0x10 + 4 * i, p[i]); bef(r + 0x60 + 4 * i, i == 2 ? 0.0f : p[i]);
            bef(r + 0x20 + 4 * i, (k >> i & 1 ? 1.0f : -1.0f) * c->half[i]);      /* the point in the body's own space */
            bef(r + 0x30 + 4 * i, v[i]); bef(r + 0xB0 + 4 * i, v[i]); bef(r + 0xA0 + 4 * i, i == 2 ? 1.0f : 0.0f);
        }
        be(r + 0xC0, 7); bef(r + 0xC4, p[2]); bef(r + 0xC8, 0.5f); bef(r + 0xCC, 0.3f); be(r + 0xE8, (uint32_t)k); be(r + 0xEC, 1);
    }
    q->count = (uint16_t)used;
    q->firstContact = __atomic_fetch_add(q->contactsUsed, used * 256, __ATOMIC_ACQ_REL);
    if (q->firstContact + used * 256 > q->contactsRoom) { q->status = 1; return; }
    memcpy(q->contacts + q->firstContact, out, used * 256);
}
static void push(Addr body, bool speed, float part)        /* part: of the push, as a way and a turn */
{
    Car* const c = carOfBody(body);
    if (!c) { bad("a push for the floor"); return; }
    Box& b = s_boxes[c->box];
    Vec lo, hi; boxOf(b, lo, hi);
    const Vec d = loadVec(body + 0x30), w = loadVec(body + 0x40);
    if (!finite3(d) || !finite3(w)) bad("a push that is no number");
    if (speed) { storeVec(b.motion + 0x10, w0(add(loadVec(b.motion + 0x10), d))); storeVec(b.motion + 0x20, w0(add(loadVec(b.motion + 0x20), w))); }
    if (part != 0) {
        storeVec(b.node + 0x90, add(loadVec(b.node + 0x90), w0(mul(d, splat(part)))));
        turnBy(*c, part * get(body + 0x40, 0), part * get(body + 0x40, 1), part * get(body + 0x40, 2));
        pose(*c); moved(b, lo, hi);
    }
    put(body + 0x30, 0, 0, 0); put(body + 0x40, 0, 0, 0);
    s_active[body] = true;
}
namespace game {
void call(ppu_context* c, Method m, uint32_t from)
{
    const Addr a = argInt(c, 3);
    switch (m.code) {
    case 0x00295BF0: push(a, true, 0.5f * loadFloat(kClock + 8)); return;
    case 0x002960D0: push(a, true, 0); return;
    case 0x002963B8: push(a, false, 1); return;
    case 0x004B1CDC: {                                     /* a contact's points as they are now */
        const Car* const k = carOfNode(load32(a + 0xC));
        if (!k) { bad("a contact of nobody"); return; }
        float p[3];
        corner(*k, (get(a + 0x20, 0) > 0) | (get(a + 0x20, 1) > 0) << 1 | (get(a + 0x20, 2) > 0) << 2, p);
        put(a + 0x10, p[0], p[1], p[2]); storeFloat(a + 0xC4, p[2] - get(a + 0x60, 2)); return;
    }
    case 0x004B1B04: {
        const Car* const k = carOfNode(load32(a + 0xC));
        if (!k) { bad("a contact of nobody"); return; }
        const float p[3] = {get(a + 0x10, 0), get(a + 0x10, 1), get(a + 0x10, 2)};
        float v[3];
        speedAt(s_boxes[k->box], p, v);
        put(a + 0x30, v[0], v[1], v[2]); put(a + 0xB0, v[0], v[1], v[2]); return;
    }
    case 0x00294E94: { world_call(c, m, from); const Box* b = boxOfBody(a); if (b) put(b->motion + 0x20, 0, 0, 0); return; }
    default: world_call(c, m, from);
    }
}
}

static void carFrame()
{
    s_frame++;
    storeFloat(kClock, s_dt); storeFloat(kClock + 8, s_dt);
    static double left; left += 1440.0 * s_dt; const uint32_t ticks = (uint32_t)left; left -= ticks; store32(kClock + 4, load32(kClock + 4) + ticks);
    step();
    for (Box& b : s_boxes) store32(b.part + 0x18, load32(b.part + 0x14));
    for (Car& c : s_cars) {
        Box& b = s_boxes[c.box];
        if (load32(b.body + 4) == 6 && s_active[b.body]) wakeBody(b.body);
        if (load32(b.body + 4) != 7) continue;
        s_ran[b.node] = s_frame; s_step[b.node] = s_dt; s_serial[b.node]++;
        Vec lo, hi; boxOf(b, lo, hi);
        const Vec v = loadVec(b.motion + 0x10), v1 = add(v, _mm_setr_ps(0, 0, -kG * s_dt, 0));
        storeVec(b.motion + 0x10, v1);
        storeVec(b.node + 0x90, add(loadVec(b.node + 0x90), w0(mul(add(v, v1), splat(0.5f * s_dt)))));
        turnBy(c, s_dt * get(b.motion + 0x20, 0), s_dt * get(b.motion + 0x20, 1), s_dt * get(b.motion + 0x20, 2));
        pose(c); moved(b, lo, hi);
    }
    pass(1);
    step();
    pass(6);
}
/* n cars side by side, 15 m apart, thrown with the same numbers at every rate */
struct Means { double flight, top, x, rest, hits, upright, awake, deepest; };
static Means throwThem(uint32_t fps, int kind, int n)
{
    static const char* const kNames[] = {"thrown by a blast", "dropped from 6 m", "slides on its wheels"};
    clear(kNames[kind]);
    s_cars.clear();
    s_dt = 1.0f / (float)fps;
    uint32_t r = 77 + (uint32_t)kind;
    auto any = [&](float a, float b) { r = r * 1664525u + 1013904223u; return a + (b - a) * (float)(r >> 8) / 16777216.0f; };
    for (int i = 0; i < n; i++) {
        const float half[3] = {any(80, 100), any(200, 260), any(60, 80)}, mass = any(900, 1600);
        const float z = kind == 0 ? half[2] + any(5, 60) : kind == 1 ? 600.0f + half[2] : half[2] + 1.0f;
        Box& b = add(0, -48000.0f + 1500.0f * (float)i, z, half[0], half[1], half[2], 7, 1, mass);
        for (int a = 0; a < 3; a++) { const float s = half[(a + 1) % 3], t = half[(a + 2) % 3]; storeFloat(load32(b.node + 0x130) + 0x60 + 20 * a, 3.0f / (mass * (s * s + t * t))); }
        store8(b.node + 0x152, 0);                         /* it turns */
        Car c; memset(&c, 0, sizeof c);
        c.box = s_boxes.size() - 1; memcpy(c.half, half, sizeof half); c.q[3] = 1; c.touched = c.rest = -1; c.flying = true;
        if (kind == 1) turnBy(c, any(-1, 1), any(-1, 1), any(-1, 1));
        s_cars.push_back(c);
        pose(s_cars.back());
        if (kind == 0) { put(b.motion + 0x10, any(500, 1400), any(-60, 60), any(350, 800)); put(b.motion + 0x20, any(-3, 3), any(-3, 3), any(-2, 2)); }
        if (kind == 2) put(b.motion + 0x10, any(700, 1300), 0, 0);
    }
    Means m; memset(&m, 0, sizeof m);
    const uint32_t frames = 14 * fps;
    for (uint32_t f = 1; f <= frames; f++) {
        carFrame();
        for (int i = 0; i < n; i++) {
            Car& c = s_cars[i];
            const Box& b = s_boxes[c.box];
            const double t = (double)f / fps, x = get(b.node + 0x90, 0), z = get(b.node + 0x90, 2), low = z - b.half[2];
            if (!isfinite(x) || !isfinite(z)) { bad("no number", i); continue; }
            if (-low > m.deepest) m.deepest = -low;
            if (load32(b.body + 4) != 7) { if (c.rest < 0) c.rest = t; continue; }
            c.rest = -1;
            const bool on = low < 2.0;
            if (on && c.touched < 0) c.touched = t;
            if (on && c.flying) c.hits++;
            if (on) c.flying = false; else if (low > 10.0) c.flying = true;
            if (c.touched >= 0 && low > c.top) c.top = low;
        }
    }
    for (int i = 0; i < n; i++) {
        const Car& c = s_cars[i];
        const Box& b = s_boxes[c.box];
        m.flight += c.touched; m.top += c.top; m.x += get(b.node + 0x90, 0); m.rest += c.rest < 0 ? 14.0 : c.rest; m.awake += c.rest < 0; m.hits += c.hits;
        m.upright += get(b.node + 0xD0, 2) > 0.7f;
        if (get(b.node + 0x90, 2) - b.half[2] < -3) bad("pressed into the floor", get(b.node + 0x90, 2) - b.half[2]);
    }
    for (double* v : {&m.flight, &m.top, &m.x, &m.rest, &m.hits, &m.upright}) *v /= n;
    printf("%-22s %3u fps: first touch %.3f s, highest hop %5.1f, end at x %6.1f, at rest after %.2f s, touches %.2f, on its wheels %3.0f%%, never at rest %.0f, deepest %.1f\n", kNames[kind], fps, m.flight, m.top, m.x, m.rest, m.hits, 100 * m.upright, m.awake, m.deepest);
    return m;
}

int main(int argc, char** argv)
{
    vm_base = (uint8_t*)_aligned_malloc(kMemory, 65536);
    memset(vm_base, 0, kMemory);
    memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    /* the game's variables they read: as in test_world.cpp */
    store32(kToc - 0x7944, kData); store32(kToc - 0x7AAC, kData); store32(kToc - 0x7D28, 0x01E18000); store32(0x01E18000 - 0x7FCC, 0x01E00010);
    store32(kData - 0x7FFC, kWalkers); store32(kData - 0x7FD0, 0x01E00020); store32(0x01E00020, 0x004B75A0); store32(kData - 0x7FC0, 0x01E00024); store32(0x01E00024, 0x0001DF74);
    store32(kData - 0x7FC8, 0x01E00040); store32(kData - 0x7FC4, 0x01E00050); put(0x01E00040, 3e38f, 3e38f, 3e38f); put(0x01E00050, -3e38f, -3e38f, -3e38f);
    storeFloat(kData - 0x7F48, -2.0f);
    s_vtable = take(0x100); s_class = take(0x10); store32(s_class + 4, 61);
    const Addr d1 = take(8), d2 = take(8); store32(d1, kNodeChanged); store32(d1 + 4, kToc); store32(d2, kNodeClass); store32(d2 + 4, kToc);
    store32(s_vtable + 0xD4, d1); store32(s_vtable + 0x10, d2);
    static pc_phys_host host;
    host.size = sizeof host; host.run = hostRun; host.threads = hostThreads; host.narrow_on = yes; host.query_on = yes; host.narrow = carNarrow;
    host.wc_on = yes; host.wc_tier = tierOf; host.wc_promote = promote; host.wc_serial = serialOf; host.wc_lead = setLead; host.wc_steady = steady; host.wc_forget = forget; host.wc_due = due; host.wc_enter = enterTime; host.wc_leave = leaveTime;
    g_host = &host;
    memset((void*)&g_on, 1, sizeof g_on); g_on.queries = false; g_on.stats = false;       /* (all others on, also those that come later) */

    const int n = argc > 1 ? atoi(argv[1]) : 60;
    for (int kind = 0; kind < 3; kind++) {
        Means m[4];
        static const uint32_t rates[4] = {30, 60, 120, 300};
        for (int i = 0; i < 4; i++) m[i] = throwThem(rates[i], kind, n);
        /* against the 60 frames: a frame of each for the flight, and what 60 tumbling cars differ by from chance alone */
        for (int i = 0; i < 4; i++) {
            const Means &a = m[i], &b = m[1];
            const double frame = 1.0 / rates[i];
            if (fabs(a.flight - b.flight) > frame + 1.0 / 60) bad("another flight", rates[i], a.flight - b.flight);
            if (fabs(a.x - b.x) > 0.04 * fabs(b.x) + 10) bad("it ends elsewhere", rates[i], a.x - b.x);
            if (fabs(a.top - b.top) > 0.15 * b.top + 1) bad("it bounces another way", rates[i], a.top - b.top);
            if (fabs(a.hits - b.hits) > 0.35) bad("another number of touches", rates[i], a.hits - b.hits);
            if (fabs(a.rest - b.rest) > 0.12 + 6 * frame) bad("another time to rest", rates[i], a.rest - b.rest);      /* (it sleeps after six updates) */
            if (fabs(a.upright - b.upright) > 0.2) bad("it lands on its wheels more or less often", rates[i], a.upright - b.upright);
            if (a.awake > 0) bad("a car never rests", rates[i], a.awake);
            if (a.deepest > 15) bad("deep in the floor", rates[i], a.deepest);
        }
    }
    printf(s_bad ? "FAILED: %d\n" : "ok\n", s_bad);
    return s_bad != 0;
}
