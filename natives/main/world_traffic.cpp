/* The road traffic as PC code at the world's rate (track C2, "city life"; groups 103-105, see s4c.h).
 *
 * What the game does, once per DRAWN frame: 0x3BA7F8 (the main loop's first half) looks after the cars around Cole: takes away
 * the ones out of reach, starts new ones, lists people and cars for the traffic job, sends a ray ahead of every car, and starts
 * the job (one for all cars, with the clock's frame length). 0x3B790C (the second half) waits for the job and gives each car its
 * speed, steering, wheels, horn and effects, and the traffic lights their colour. The car's own update (0x478E98, not here) then
 * puts the car where the job wrote it: the place entry+0x140 (x, y) and the direction entry+0x160.
 *
 * Here:
 *  - Both run at the world's rate, the job with the time since ITS last run. What the job has to say once (a change of state,
 *    an effect, the horn) is given on exactly once, in the frame it ran in. A frame between two runs starts no job, waits for none.
 *  - In every frame each car's place and direction are the point of the way between the job's last two answers that the
 *    frame's time has come to (city_rates.h Drive): a car that is updated in every frame drives as smoothly as before, one that
 *    is updated less often is where it should be when its turn comes, and no driven distance is lost.
 *  - The PC code owns both functions from their entry. A run in which something begins or ends (a car leaves, a driver gets in or
 *    out, the roads around Cole are gathered anew) is the game's own function, whole, with the same time step: those are rare
 *    and touch much of the rest of the game. A new car's place is looked for by the PC code; the game makes the car.
 *  - A car's ray, wheels and steering follow its tier: near in every frame (the wheels) or run (the ray), far ones take turns,
 *    hidden ones only count how far the wheels have turned.
 *
 * World clock: tiers come from wc_tier(car). wc_due is NOT asked for a car here: it is the car's own update that is due or not,
 * and a second question would take that turn away. The manager's own pace is kept in s_rate (30 Hz of game time).
 *
 * Bad numbers: a run's step is 0..0.1 s; a car whose place, axes, speed or steering are no numbers makes the run the game's. */
#include <stdio.h>
#include <stdlib.h>

#include "s4c_common.h"
#include "city_rates.h"
#include "game_functions.h"
#include "draw_dispatch.h"          /* groupOn */
#include "math3d.h"
#include "world_clock.h"

namespace game {
namespace {

/* ---- the game's functions still called ---- */
enum : uint32_t {
    kTraffic = 0x003BA7F8, kSlots = 0x003B790C,
    kWaitJob = 0x003B6D3C, kStartJob = 0x003BD360, kClearEntry = 0x003BD988, kSetState = 0x004767D4, kApplySlot = 0x00476EC0,
    kLightState = 0x0036DFF0, kEngineSound = 0x0028C960, kRandom = 0x004F2BC4, kRayObject = 0x00285374,
    kLaneSpeed = 0x003BBE24, kLaneRoom = 0x003BC17C, kLanePlace = 0x003BD894, kInCamera = 0x0047E810, kLanePoint = 0x003BD8F8,
    kLaneSide = 0x003BBE84, kNewCar = 0x003B8FE4, kFrontLeft = 0x00477BE4, kFrontRight = 0x00477A68,
};
const Addr kPlayer = 0x00AA12A0, kRoadsStale = 0x00B03B50, kPeople = 0x00A84A90, kClock = 0x00A2C500, kRandomState = 0x00B76350,
           kRayGrid = 0x00A784F0;

/* the traffic manager T */
enum : uint32_t {
    T_SPAWNERS = 0x070, T_DRIVERS = 0x060, T_REACH = 0x150, T_DRIVER_REACH = 0x160, T_DRIVER_RADIUS = 0x144, T_TIME = 0x170, T_DT = 0x174,
    T_NPEOPLE = 0x180, T_NENTRIES = 0x184, T_ROADS = 0x190, T_LANES = 0x1A0, T_PEOPLE = 0x1B0, T_PEOPLE_OBJ = 0x1C0, T_ENTRIES = 0x1D0,
    T_CARS = 0x1E0, T_LIGHTS = 0x1F0, T_LIGHT_OBJ = 0x200, T_JOB = 0x210, T_LOOSE = 0x214, T_SKIP = 0x224, T_HOLD = 0x228,
};
/* a car's entry, 0x410 bytes: what the job reads and writes */
enum : uint32_t {
    E_MATRIX = 0x000, E_INVERSE = 0x040, E_PLACE = 0x080, E_NOSE = 0x090, E_TAIL = 0x0A0, E_LEFT = 0x0B0, E_LEFT_OWN = 0x0C0,
    E_RIGHT_OWN = 0x0D0, E_RIGHT = 0x0E0, E_VELOCITY = 0x0F0, E_FEELERS = 0x100, E_TO = 0x140, E_TO_DIR = 0x160, E_STATE = 0x190,
    E_ROAD = 0x198, E_LANE = 0x19C, E_AT = 0x1A0, E_SPEED = 0x344, E_STEER = 0x348, E_ONCE = 0x358, E_HEIGHT = 0x3B8, E_BLOCKED = 0x3C0,
    kEntryBytes = 0x410,
};
enum : uint32_t { kNone = 0xFFFFFFFFu, kTram = 4 };            /* kTram: a car on a rail (its place comes from the rail, not the job) */

/* ---- counts (PS3_PC_MAIN3_STATS=1) ---- */
Main3Stat s_statFrame = {"city traffic: frames (items = runs of the manager, game = runs left to the game)"},
          s_statCars = {"city traffic: car records filled (items = rays sent, game = calls)"},
          s_statApply = {"city traffic: cars given the job's answer (items = wheels turned, game = calls)"},
          s_statShow = {"city traffic: frames between runs (items = cars moved along)"};

/* ---- PC state: the manager's pace and each slot's way ---- */
enum { kSlotMax = 256 };                                        /* more slots than that: the rest move at the job's rate, as if near no player */
struct Way {
    Addr car;
    bool known, shownOnce;                                      /* known: to/dir are the job's last answer for this car */
    uint8_t held;                                               /* runs in a row the car itself has not been updated */
    float x, y;                                                 /* the way's start */
    float shownX, shownY;                                       /* where the last frame put it */
    float carX, carY;                                           /* where the car was at the last run */
    float wheelTime, steer;                                     /* game time the wheels have not turned yet; the steering last shown */
    Vec to, dir, dir0, shownDir;                                /* the job's answer as it wrote it, the direction it started with, the last shown */
};
struct City {
    Addr manager;
    Rate rate;
    Drive drive;
    bool ranThisFrame, haveStep;
    uint32_t runs;
    Way way[kSlotMax];
};
City s_city;
bool s_pc, s_byTier, s_slotsHooked;
ppu_hook_fn s_beforeTraffic, s_beforeSlots;

void runOld(ppu_context* c, ppu_hook_body body, ppu_hook_fn before) { if (before) before(c, body); else runBody(c, body); }
void runOldWith(ppu_context* c, ppu_hook_body body, ppu_hook_fn before, float dt)
{
    wc_enter(dt);
    runOld(c, body, before);
    wc_leave();
}

PC_INLINE bool finite(float f) { return f - f == 0.0f; }
PC_INLINE bool finite3(Vec v) { const Vec d = sub(v, v); return (_mm_movemask_ps(_mm_cmpeq_ps(d, zero())) & 7) == 7; }
PC_INLINE float laneX(Vec v) { return first(v); }
PC_INLINE float laneY(Vec v) { return first(lane<1>(v)); }
PC_INLINE float laneZ(Vec v) { return first(lane<2>(v)); }
PC_INLINE float laneW(Vec v) { return first(lane<3>(v)); }
PC_INLINE Vec flat(Vec v) { return _mm_blend_ps(v, _mm_setr_ps(0, 0, 0, 1), 12); }                     /* z = 0, w = 1 */
/* the point p (radius 1) touches the ball b (x, y, z, radius); not a number: no */
PC_INLINE bool touches(Vec p, Vec b, float radius = 1.0f)
{
    const Vec d = sub(p, b);
    const float r = radius + laneW(b);
    return r * r > first(dot3(d, d));
}
PC_INLINE float gameFloat(const ppu_context* c) { return (float)c->fpr[1]; }

uint32_t gameRandom(ppu_context* c, uint32_t below, uint32_t at)
{
    setInt(c, 3, kRandomState);
    callGame(c, kRandom, at);
    return below ? argInt(c, 3) % below : 0;
}

/* how often this car's own details are looked after: 1 = every run, 2, 4 = every second, fourth (the cars take turns) */
PC_INLINE uint32_t turn(int tier) { return tier <= kWorld ? 1u : tier == kFar ? 2u : 4u; }
PC_INLINE int tierOf(Addr car) { return s_byTier ? wc_tier(car) : (int)kWorld; }

PC_INLINE Addr entryAt(Addr t, uint32_t i) { return load32(t + T_ENTRIES) + i * kEntryBytes; }
PC_INLINE Addr carAt(Addr t, uint32_t i) { return load32(load32(t + T_CARS) + 4 * i); }
PC_INLINE uint32_t entryCount(Addr t) { const int32_t n = (int32_t)load32(t + T_ENTRIES + 4); return n > 0 ? (uint32_t)n : 0u; }
PC_INLINE bool dying(Addr car) { return (int8_t)load8(car + 0x158) > 0; }
PC_INLINE bool driving(Addr car) { return load32(car + 0x304) - 2u <= 3u; }                           /* 0x473F3C: it follows its entry */

/* ================================================= the ray ahead ================================================= */
/* 0x3B8790: does something solid stand on the line of the car's four feelers (entry+0x100..0x130)? -> entry+0x3C0 */
struct Near { Addr object[128]; uint32_t n; };
bool rayAhead(ppu_context* c, Addr entry, Addr car, const Mat4& m)
{
    Vec p[4];
    const float height = loadFloat(entry + E_HEIGHT);
    for (uint32_t k = 0; k < 4; k++) p[k] = _mm_blend_ps(transform(m, loadVec(entry + E_FEELERS + 16 * k)), m.pos, 4);
    Vec lo = p[0], hi = p[0];
    for (uint32_t k = 1; k < 4; k++) { lo = _mm_min_ps(lo, p[k]); hi = _mm_max_ps(hi, p[k]); }
    const Vec up = _mm_setr_ps(0, 0, height, 0);
    lo = sub(lo, up); hi = add(hi, up);
    if (!finite3(lo) || !finite3(hi) || !(laneX(lo) > -3.0e7f && laneY(lo) > -3.0e7f && laneX(hi) < 3.0e7f && laneY(hi) < 3.0e7f)) return false;
    const Vec cl = _mm_floor_ps(mul(lo, splat(0.001f))), ch = _mm_floor_ps(mul(hi, splat(0.001f)));
    const int x0 = (int)laneX(cl), x1 = (int)laneX(ch), y0 = (int)laneY(cl), y1 = (int)laneY(ch);
    const Addr cells = load32(kRayGrid + 0x18);
    const uint32_t kind = load32(car + 0x878), self = load32(car + 0x2FC);
    Near seen; seen.n = 0;
    uint32_t cellsLeft = 128;
    for (int x = x0; x <= x1; x++)
        for (int y = y0; y <= y1; y++) {
            if (!cellsLeft--) return false;
            Cursor it;
            it.start(cells + 12u * (((uint32_t)y & 0x3Fu) + (((uint32_t)x & 0x3Fu) << 6)));
            for (Addr o = it.next(); o; o = it.next()) {
                if (load32(o + 0x24) == kNone || load32(o + 0x30) != kind) continue;
                const Addr owner = load32(load32(o + 0x3C) + 4);
                if (owner == self) continue;
                const Vec olo = loadVec(o), ohi = loadVec(o + 0x10);
                if ((_mm_movemask_ps(_mm_and_ps(_mm_cmpgt_ps(hi, olo), _mm_cmpgt_ps(ohi, lo))) & 7) != 7) continue;
                bool again = false;                             /* it lies in several cells: asked once */
                for (uint32_t k = 0; k < seen.n && !again; k++) again = seen.object[k] == o;
                if (again) continue;
                if (seen.n < 128) seen.object[seen.n++] = o;
                if (const Addr e = load32(owner + 0x1C)) {
                    c->gpr[3] = e;
                    callMethod(c, method(e, 0x10), 0x003B8AE8);
                    if (load32(argInt(c, 3) + 4) == 0x44 && driving(e)) continue;      /* another car on the road: the job knows it */
                }
                for (uint32_t k = 0; k < 3; k++) {
                    StackFrame f(c, 0x50);
                    const Addr room = f.room();
                    store32(room, 0); store32(room + 4, 1);
                    store32(room + 8, 0); store32(room + 12, room + 0x20);
                    storeFloat(room + 0x10, -height); storeFloat(room + 0x14, height);
                    store32(room + 0x18, kNone); store32(room + 0x1C, 0);
                    setInt(c, 3, o); setInt(c, 4, room + 0x10); setInt(c, 5, o); setInt(c, 6, load32(o + 0x2C));
                    setVec(c, 2, p[k]); setVec(c, 3, p[k + 1]);
                    callGame(c, kRayObject, 0x003B8B44);
                    if (argInt(c, 3)) return true;
                }
            }
        }
    return false;
}

/* ================================================= 0x3BA7F8 ================================================= */
/* Does anything begin or end in this run that the game's own code has to do? Reads only. live[]: the cars per kind. */
struct Census { uint32_t live[8]; int32_t cars, drivers; };
bool plainRun(ppu_context* c, Addr t, Vec driverReach, Census& n)
{
    n = Census{};
    if (load8(t + T_SKIP)) return false;
    const Addr people = load32(kPeople);
    const Vec reach = loadVec(t + T_REACH);
    const uint32_t slots = entryCount(t);
    for (uint32_t i = 0; i < slots; i++) {
        const Addr entry = entryAt(t, i);
        if (load32(entry + E_STATE) == kNone) continue;
        const Addr car = carAt(t, i);
        if (!car || dying(car)) return false;
        const Vec at = loadVec(entry + E_PLACE);
        if (!finite3(at) || !finite3(loadVec(car + 0xE0)) || !touches(flat(at), reach)) return false;
        if (load32(car + 0x314)) {
            if (!touches(w1(at), driverReach)) return false;
            n.drivers++;
        }
        const uint32_t kind = load32(car + 0x880);
        if (kind > 6) return false;
        n.live[kind]++; n.cars++;
    }
    const Addr loose = load32(t + T_LOOSE);
    const int32_t looseCount = (int32_t)load32(t + T_LOOSE + 4);
    for (int32_t i = 0; i < looseCount; i++) {                  /* cars that left the road (someone took them) */
        const Addr car = load32(loose + 4u * (uint32_t)i);
        if (!car) continue;
        c->gpr[3] = car;
        node_get_position(c);
        const Vec at = argVec(c, 2);
        if (!touches(flat(at), reach)) return false;
        if (load32(car + 0x314)) {
            if (people && !touches(w1(at), driverReach)) return false;
            n.drivers++;
        }
        const uint32_t kind = load32(car + 0x880);
        if (kind > 6) return false;
        n.live[kind]++; n.cars++;
    }
    if (people && (int32_t)load32(t + T_DRIVERS) > n.drivers)   /* a driver is missing: is there a car to put one in? */
        for (uint32_t i = 0; i < slots; i++) {
            if (load32(entryAt(t, i) + E_STATE) == kNone) continue;
            const Addr car = carAt(t, i);
            if (load8(car + 0x301) && !load32(car + 0x314) && touches(w1(loadVec(car + 0xE0)), driverReach)) return false;
        }
    return true;
}

/* one try for a new car: a place on a lane within reach, out of sight, free of other cars */
void tryNewCar(ppu_context* c, Addr t, Vec player)
{
    const uint32_t roads = load32(t + T_ROADS + 4);
    if ((int32_t)roads <= 0) return;
    const uint32_t roadAt = gameRandom(c, roads, 0x003BB764);
    const Addr road = load32(load32(t + T_ROADS) + 4 * roadAt);
    const uint32_t lanes = load32(road + 8);
    const uint32_t laneIndex = gameRandom(c, lanes, 0x003BB7A0);
    if (!lanes) return;
    const Addr lane = road + load32(road + 0xC) + 272u * laneIndex;
    if (!load8(lane + 8)) return;
    const uint32_t rows = load32(lane + 0xC8) + load32(lane + 0xCC);
    const uint32_t row = gameRandom(c, rows, 0x003BB894);
    if (!rows) return;
    setInt(c, 3, lane); setInt(c, 4, row);
    callGame(c, kLaneSpeed, 0x003BB8C0);
    setInt(c, 3, lane);
    callGame(c, kLaneRoom, 0x003BB8CC);
    const float room = gameFloat(c) - 1000.0f;
    if (!(room >= 1000.0f)) return;                             /* (not a number: no car) */
    setInt(c, 3, kRandomState);
    callGame(c, kRandom, 0x003BB8E4);
    const float along = room == 1000.0f ? 1000.0f : (room - 1000.0f) * ((float)argInt(c, 3) * 2.32830644e-10f) + 1000.0f;
    c->fpr[1] = along;
    setInt(c, 3, lane); setInt(c, 5, row);
    callGame(c, kLanePlace, 0x003BB900);
    const Vec at = argVec(c, 2);
    if (!finite3(at) || !touches(flat(at), loadVec(t + T_REACH))) return;
    setInt(c, 3, load32(kPlayer)); setInt(c, 8, 1);
    c->fpr[1] = 1000.0;
    setVec(c, 2, at);
    callGame(c, kInCamera, 0x003BB974);
    const Vec away = sub(at, player);
    if ((argInt(c, 3) & 0xFF) && first(dot3(away, away)) < 1.0e8f) return;      /* it would be seen appearing */
    const uint32_t slots = entryCount(t);
    for (uint32_t i = 0; i < slots; i++) {
        if (load32(entryAt(t, i) + E_STATE) == kNone) continue;
        const Addr car = carAt(t, i);
        if (!car) continue;
        const Vec middle = transform(loadMat4(car + 0xB0), loadVec(car + 0x890));
        const float r = 1000.0f + loadFloat(car + 0x8AC);
        const Vec d = sub(at, middle);
        if (r * r > first(dot3(d, d))) return;
    }
    setInt(c, 3, lane); setVec(c, 2, at);
    callGame(c, kLanePoint, 0x003BBB28);
    Vec dir = loadVec(lane + load32(lane + 0xD4) + 16u * argInt(c, 3));
    setInt(c, 3, lane); setInt(c, 4, row);
    callGame(c, kLaneSide, 0x003BBB4C);
    const uint32_t side = argInt(c, 3);
    if (!side) dir = negate(dir);
    setInt(c, 3, t); setInt(c, 4, load32(lane + 4 * side + 0x108));
    setVec(c, 2, at); setVec(c, 3, dir);
    callGame(c, kNewCar, 0x003BBB94);
    const uint32_t slot = argInt(c, 3);
    if (slot == kNone || slot >= entryCount(t)) return;
    const Addr entry = entryAt(t, slot);
    store32(entry + E_STATE, 2);
    store32(entry + E_ROAD, roadAt); store32(entry + E_LANE, laneIndex); store32(entry + E_AT, row);
    if (slot < kSlotMax) s_city.way[slot] = Way{};
    if (const Addr car = carAt(t, slot)) wc_promote(car, 0.5f); /* it settles on its wheels: every frame until then */
}

/* 0x324A00: the bone of a model's skeleton with this id, -1 = none (1000 and up: past the skeleton's own bones) */
int32_t boneOf(Addr model, uint32_t id)
{
    const Addr table = load32(model + 0x110);
    if (!table) return -1;
    const Addr h = table + 0x1C;
    const uint32_t buckets = load32(h + 0xC);
    if (!load32(h) || !buckets) return -1;
    const int16_t start = (int16_t)load16(load32(h + 8) + 2 * (id % buckets));
    if (start < 0) return -1;
    const Addr list = load32(h + 0x10), ids = load32(h + 4);
    for (uint32_t at = (uint32_t)start, steps = 0; steps < 1024; at++, steps++) {
        const uint16_t e = load16(list + 2 * at);
        const int32_t k = e & 0x7FFF;
        if (load32(ids + 4u * (uint32_t)k) == id) {
            const int32_t past = k - (int16_t)load16(table + 2);
            return past < 0 ? k : past + 1000;
        }
        if (e & 0x8000) break;
    }
    return -1;
}

/* the people the job's cars stop for */
void listPeople(ppu_context* c, Addr t)
{
    const int32_t n = (int32_t)load32(t + T_PEOPLE_OBJ + 4);
    const Addr objects = load32(t + T_PEOPLE_OBJ), records = load32(t + T_PEOPLE);
    for (int32_t i = 0; i < n; i++) {
        const Addr o = load32(objects + 4u * (uint32_t)i), rec = records + 0x30u * (uint32_t)i;
        if (!o || load32(o + 0x11C) >> 31) { store8(rec + 0x20, 1); continue; }
        const Vec at = loadVec(load32(o + 0xF8) + 64u * (uint32_t)(boneOf(load32(o + 0x14), 0x1F1) + 1) + 0x30);
        c->gpr[3] = o;
        node_get_velocity(c);
        const Vec v = argVec(c, 2);
        if (!finite3(at) || !finite3(v)) { store8(rec + 0x20, 1); continue; }  /* nobody there, rather than a place that is none */
        storeVec(rec, _mm_blend_ps(at, splat(50.0f), 8));
        storeVec(rec + 0x10, v);
        store8(rec + 0x20, 0);
    }
    store32(t + T_NPEOPLE, load32(t + T_PEOPLE + 4));
}

/* The matrix the job starts from: the car's, unless the car's own update has not come round since the last run (it is far or
 * hidden): then where the way has led it meanwhile, or the time in between would be driven twice from the same place. */
Mat4 carMatrix(Addr car, Way* w)
{
    Mat4 m = loadMat4(car + 0xB0);
    if (!w) return m;
    const float x = laneX(m.pos), y = laneY(m.pos);
    const bool still = w->known && w->shownOnce && w->car == car && w->carX == x && w->carY == y;
    const float dx = w->shownX - x, dy = w->shownY - y;
    if (still && w->held < 4 && load32(car + 0x880) != kTram && driving(car) && dx * dx + dy * dy > 1.0e-4f) {
        w->held++;
        m.pos = _mm_blend_ps(m.pos, _mm_setr_ps(w->shownX, w->shownY, 0, 0), 3);
        const float ax = laneX(m.y), ay = laneY(m.y), bx = laneX(w->shownDir), by = laneY(w->shownDir);
        const float k = (ax * ax + ay * ay) * (bx * bx + by * by);
        if (k > 1.0e-6f && k < 1.0e6f) {
            const float r = 1.0f / sqrtf(k), cs = (ax * bx + ay * by) * r, sn = (ax * by - ay * bx) * r;
            if (cs > 0.85f) {                                   /* (a turn of up to 30 degrees; more is no driving) */
                const Mat4 turned = {_mm_setr_ps(cs, sn, 0, 0), _mm_setr_ps(-sn, cs, 0, 0), _mm_setr_ps(0, 0, 1, 0), _mm_setr_ps(0, 0, 0, 1)};
                m.x = _mm_blend_ps(rotate(turned, m.x), m.x, 8);
                m.y = _mm_blend_ps(rotate(turned, m.y), m.y, 8);
                m.z = _mm_blend_ps(rotate(turned, m.z), m.z, 8);
            }
        }
        return m;
    }
    w->held = 0;
    w->carX = x; w->carY = y;
    return m;
}

/* one car's record for the job -> calls made */
void fillEntry(ppu_context* c, Addr entry, Addr car, uint32_t i, uint64_t& rays)
{
    Way* w = i < kSlotMax ? &s_city.way[i] : 0;
    const Mat4 m = carMatrix(car, w);
    storeMat4(entry + E_MATRIX, m);
    const Vec det = dot3(cross(m.x, m.y), m.z);
    if (fabsf(first(det)) > 1.0e-6f) storeMat4(entry + E_INVERSE, inverse(m));     /* (a flat matrix: the last inverse stays) */
    storeVec(entry + E_PLACE, m.pos);
    const Vec base = flat(m.pos);
    const float x = laneX(m.x), y = laneY(m.x), len2 = x * x + y * y;
    float cs = 1.0f, sn = 0.0f;                                 /* the heading alone: roads are flat to the job */
    if (len2 > 1.0e-12f) { const float r = 1.0f / sqrtf(len2); cs = x * r; sn = y * r; }
    const Mat4 yaw = {_mm_setr_ps(cs, sn, 0, 0), _mm_setr_ps(-sn, cs, 0, 0), _mm_setr_ps(0, 0, 1, 0), base};
    const float middle = loadFloat(car + 0x890), half = loadFloat(car + 0x8A0);
    storeVec(entry + E_NOSE, transform(yaw, _mm_setr_ps(middle + half, 0, 0, 1)));
    storeVec(entry + E_TAIL, transform(yaw, _mm_setr_ps(middle - half, 0, 0, 1)));
    Vec left, right;
    if (load32(car + 0x880) == kTram) {
        setInt(c, 3, car); callGame(c, kFrontLeft, 0x003BAD8C); left = argVec(c, 2);
        setInt(c, 3, car); callGame(c, kFrontRight, 0x003BAD9C); right = argVec(c, 2);
    } else {
        left = mul(add(loadVec(car + 0x380), loadVec(car + 0x420)), splat(0.5f));
        right = mul(add(loadVec(car + 0x4C0), loadVec(car + 0x560)), splat(0.5f));
    }
    left = flat(left); right = flat(right);
    storeVec(entry + E_LEFT_OWN, left);
    storeVec(entry + E_RIGHT_OWN, right);
    storeVec(entry + E_LEFT, transform(yaw, left));
    storeVec(entry + E_RIGHT, transform(yaw, right));
    c->gpr[3] = car;
    node_get_velocity(c);
    storeVec(entry + E_VELOCITY, argVec(c, 2));
    if ((s_city.runs + i) % turn(tierOf(car)) == 0) {
        rays++;
        store8(entry + E_BLOCKED, rayAhead(c, entry, car, m) ? 1 : 0);
    }
}

void trafficRun(ppu_context* c, ppu_hook_body body, Addr t, float step)
{
    const Addr player = load32(kPlayer);
    const Vec at = loadVec(player + 0xA0), gone = sub(flat(at), loadVec(t + T_REACH));
    const float far2 = first(dot3(gone, gone));
    const Vec driverReach = _mm_blend_ps(at, splat(loadFloat(t + T_DRIVER_RADIUS)), 8);
    Census n;
    bool plain = s_pc && player && finite3(at) && !load8(kRoadsStale) && far2 <= 1500.0f * 1500.0f;
    if (plain) {
        const ppu_context entry = *c;                           /* (a run left to the game starts with the registers it came with) */
        plain = plainRun(c, t, driverReach, n);
        *c = entry;
    }
    if (!plain) {
        main3Count(s_statFrame, 1, 1);
        runOldWith(c, body, s_beforeTraffic, step);
        return;
    }
    main3Count(s_statFrame, 1, 0);
    const uint64_t lr = c->lr;
    const uint32_t callsBefore = t_gameCalls;
    storeVec(t + T_DRIVER_REACH, driverReach);
    const Addr kinds = load32(t + T_SPAWNERS);
    int32_t wanted = 0;
    for (uint32_t k = 0; k < 7; k++) {
        wanted += (int32_t)load32(kinds + 24 * k);
        store32(kinds + 24 * k + 4, n.live[k]);
    }
    if ((int32_t)load32(t + T_HOLD) > 0) wanted = 0;
    if (wanted > n.cars) tryNewCar(c, t, at);
    listPeople(c, t);
    const uint32_t slots = entryCount(t);
    uint64_t rays = 0;
    for (uint32_t i = 0; i < slots; i++) {
        const Addr entry = entryAt(t, i), car = carAt(t, i);
        if (load32(entry + E_STATE) == kNone || !car) continue;
        fillEntry(c, entry, car, i, rays);
    }
    store32(t + T_NENTRIES, slots);
    store32(t + T_TIME, load32(kClock + 4));
    storeFloat(t + T_DT, step);
    {
        StackFrame f(c, 0x10);
        setInt(c, 3, f.room()); setInt(c, 4, t + T_TIME); setInt(c, 5, load32(t + T_ROADS)); setInt(c, 6, load32(t + T_LANES));
        setInt(c, 7, load32(t + T_PEOPLE)); setInt(c, 8, load32(t + T_ENTRIES)); setInt(c, 9, load32(t + T_LIGHTS));
        callGame(c, kStartJob, 0x003BAE80);
        store32(t + T_JOB, load32(f.room()));
    }
    c->lr = lr;
    main3Count(s_statCars, rays, t_gameCalls - callsBefore);
}

/* The job goes on from what it wrote itself: its answers go back into the entries before it (or the game) reads them. */
void putAnswersBack(Addr t)
{
    const uint32_t slots = entryCount(t);
    for (uint32_t i = 0; i < slots && i < kSlotMax; i++) {
        const Way& w = s_city.way[i];
        const Addr entry = entryAt(t, i);
        if (!w.known || !w.shownOnce || load32(entry + E_STATE) == kNone || carAt(t, i) != w.car) continue;
        storeVec(entry + E_TO, w.to);
        storeVec(entry + E_TO_DIR, w.dir);
    }
}

void trafficHook(ppu_context* c, ppu_hook_body body)
{
    if (!s_slotsHooked || !wc_on()) { runOld(c, body, s_beforeTraffic); return; }      /* (a lift without 0x3B790C's slot: as it was) */
    const Addr t = argInt(c, 3);
    City& city = s_city;
    if (city.manager != t) {                                    /* another level: nothing known */
        memset((void*)&city, 0, sizeof city);
        city.manager = t;
        city.rate.since = kWorldStep;
    }
    const float dt = cleanStep(loadFloat(kClock + 8));
    city.drive.frame(dt);
    if (load8(kRoadsStale) || load8(t + T_SKIP)) city.rate.since = kWorldStep;         /* the roads around Cole changed: now */
    if (!city.rate.due(dt, kWorldStep)) { main3Count(s_statFrame, 0, 0); return; }
    city.runs++;
    if (city.haveStep) putAnswersBack(t);
    city.ranThisFrame = true;
    trafficRun(c, body, t, city.drive.beginStep());
}

/* ================================================= 0x3B790C ================================================= */
/* the wheels of a car that drove for dt at this speed: how far they turned, and (seen) how they stand */
uint32_t turnWheels(ppu_context* c, Addr car, float speed, float steer, float dt, bool seen)
{
    uint32_t turned = 0;
    for (uint32_t k = 0; k < 8; k++) {
        const Addr s = car + 0x360 + 0xA0 * k, node = load32(s + 4);
        if (!node) continue;
        const float radius = loadFloat(s + 8);
        const float rate = fabsf(radius) > 1.0e-3f ? speed / radius : 0.0f;
        const float angle = wrapAngle(rate * dt + loadFloat(s + 0x54));
        storeFloat(s + 0x58, rate);
        storeFloat(s + 0x54, angle);
        if (!seen) continue;
        float q[4];
        wheelRotation(loadFloat(s + 0x50), angle, q);
        storeVec(node + 0x80, _mm_loadu_ps(q));
        c->gpr[3] = node;
        callMethod(c, method(node, 0x5C), 0x00475A84);
        turned++;
    }
    /* the steering wheel */
    const Addr wheel = load32(car + 0x2E0);
    float q[4], to[4];
    if (seen && wheel) {
        _mm_storeu_ps(q, loadVec(wheel + 0x80));
        if (setRoll(q, -steer, to)) {
            storeVec(wheel + 0x80, _mm_loadu_ps(to));
            c->gpr[3] = wheel;
            callMethod(c, method(wheel, 0x5C), 0x00476FF8);
        }
    }
    return turned;
}

/* 0x476EC0: the job's answer for one car. false: something happens (an effect, the horn, no number): the game's own */
bool applyAnswer(ppu_context* c, Addr car, Addr entry, uint32_t i, uint64_t& wheels)
{
    const float speed = loadFloat(entry + E_SPEED), steer = loadFloat(entry + E_STEER);
    const uint32_t once = load32(entry + E_ONCE + 4);           /* (the doubleword's low half: bits 31 and 30, two effects) */
    if (!finite(speed) || !finite(steer) || once >> 30) return false;
    if (load32(car + 0x314) && (load8(car + 0x31C) || (int32_t)load32(kClock + 4) > (int32_t)load32(car + 0x318))) return false;
    const uint32_t state = load32(entry + E_STATE);
    if (load32(car + 0x304) != state) { setInt(c, 3, car); setInt(c, 4, state); callGame(c, kSetState, 0x00476F1C); }
    const uint32_t sound = speed == 0.0f ? kNone : 1u;
    if (speed != 0.0f) { setInt(c, 3, car); setInt(c, 4, 1); callMethod(c, method(car, 0x94), 0x0047722C); }
    const Addr engine = load32(car + 0x2FC);
    if (engine && load32(engine + 0x104) != sound) { setInt(c, 3, engine); setInt(c, 4, sound); callGame(c, kEngineSound, 0x00476F44); }
    if (load32(car + 0x880) == kTram) return true;
    storeFloat(car + 0x3B0, steer);                             /* the two front wheels */
    storeFloat(car + 0x450, steer);
    Way* w = i < kSlotMax ? &s_city.way[i] : 0;
    const float time = w ? w->wheelTime : s_city.drive.step;
    const int tier = tierOf(car);
    if ((s_city.runs + i) % turn(tier)) return true;            /* its turn comes; the time is kept */
    const bool same = w && w->shownOnce && speed == 0.0f && fabsf(steer - w->steer) < 1.0e-4f;
    if (!same) wheels += turnWheels(c, car, speed, steer, time, tier != kHidden);
    if (w) {
        w->wheelTime = 0.0f;
        w->steer = tier == kHidden ? 1.0e9f : steer;            /* (hidden: not shown yet) */
    }
    return true;
}

/* the job's answers of this run: where each car's way leads */
void takeAnswers(Addr t)
{
    const uint32_t slots = entryCount(t);
    for (uint32_t i = 0; i < kSlotMax; i++) {
        Way& w = s_city.way[i];
        const Addr entry = i < slots ? entryAt(t, i) : 0, car = entry ? carAt(t, i) : 0;
        if (!car || load32(entry + E_STATE) == kNone || load32(car + 0x880) == kTram) {
            if (i >= slots && !w.car) break;
            w = Way{};
            continue;
        }
        const bool sameCar = w.car == car && w.shownOnce;
        if (!sameCar) {
            const float time = w.car == car ? w.wheelTime : 0.0f;
            w = Way{};
            w.car = car; w.wheelTime = time; w.steer = 1.0e9f;
            const Vec p = loadVec(car + 0xE0);
            w.carX = laneX(p); w.carY = laneY(p);
        }
        w.to = loadVec(entry + E_TO);
        w.dir = loadVec(entry + E_TO_DIR);
        const Vec from = loadVec(entry + E_MATRIX + 0x30);
        w.x = laneX(from); w.y = laneY(from);
        w.dir0 = sameCar ? w.shownDir : w.dir;
        const float dx = laneX(w.to) - w.x, dy = laneY(w.to) - w.y;
        /* a jump, no driving (over 10 m in a step), or no number: at once, as it came */
        w.known = finite3(w.to) && finite3(w.dir) && finite3(w.dir0) && dx * dx + dy * dy < 1.0e6f;
        if (w.known && !(first(dot3(w.dir, w.dir0)) > 0.0f)) w.dir0 = w.dir;
    }
}

/* every frame: each car's point of its way, where its own update looks for it */
void showWay(Addr t, float part)
{
    const uint32_t slots = entryCount(t);
    uint64_t moved = 0;
    for (uint32_t i = 0; i < slots && i < kSlotMax; i++) {
        Way& w = s_city.way[i];
        if (!w.car || !w.known) continue;
        const Addr entry = entryAt(t, i);
        if (load32(entry + E_STATE) == kNone || carAt(t, i) != w.car) { w = Way{}; continue; }   /* gone since */
        Vec to = w.to, dir = w.dir;
        if (part < 1.0f) {
            const float x = w.x + (laneX(w.to) - w.x) * part, y = w.y + (laneY(w.to) - w.y) * part;
            to = _mm_blend_ps(w.to, _mm_setr_ps(x, y, 0, 0), 3);
            const Vec mix = mulAdd(sub(w.dir, w.dir0), splat(part), w.dir0);
            const float l2 = first(dot3(mix, mix)), want = first(dot3(w.dir, w.dir));
            if (l2 > 1.0e-8f) dir = _mm_blend_ps(mul(mix, splat(sqrtf(want / l2))), w.dir, 8);
        }
        storeVec(entry + E_TO, to);
        storeVec(entry + E_TO_DIR, dir);
        w.shownX = laneX(to); w.shownY = laneY(to); w.shownDir = dir;
        w.shownOnce = true;
        moved++;
    }
    main3Count(s_statShow, moved, 0);
}

/* the wheels of the cars near Cole, in the frames between two runs */
void turnNearWheels(ppu_context* c, Addr t, float dt)
{
    const uint32_t slots = entryCount(t);
    for (uint32_t i = 0; i < slots && i < kSlotMax; i++) {
        Way& w = s_city.way[i];
        if (!w.car) continue;
        w.wheelTime = w.wheelTime + dt < 1.0f ? w.wheelTime + dt : 1.0f;
        if (s_city.ranThisFrame || !s_byTier) continue;
        const Addr entry = entryAt(t, i);
        if (load32(entry + E_STATE) == kNone || carAt(t, i) != w.car || dying(w.car) || !driving(w.car) || wc_tier(w.car) != kEveryFrame) continue;
        const float speed = loadFloat(entry + E_SPEED), steer = loadFloat(entry + E_STEER);
        if (speed == 0.0f || !finite(speed) || !finite(steer)) continue;
        turnWheels(c, w.car, speed, steer, w.wheelTime, true);
        w.wheelTime = 0.0f;
        w.steer = steer;
    }
}

void slotsRun(ppu_context* c, Addr t)
{
    const uint32_t callsBefore = t_gameCalls;
    uint64_t wheels = 0;
    setInt(c, 3, t);
    callGame(c, kWaitJob, 0x003B7944);
    store8(t + T_JOB, 0xFF);                                    /* waited for: its number may be another job's by the next run */
    for (uint32_t i = 0; i < entryCount(t); i++) {
        const Addr entry = entryAt(t, i), car = carAt(t, i);
        if (load32(entry + E_STATE) == kNone) continue;
        if (!car || dying(car)) {
            setInt(c, 3, entry); callGame(c, kClearEntry, 0x003B7960);
            if (car) { setInt(c, 3, car); setInt(c, 4, 1); callGame(c, kSetState, 0x003B7970); }
            continue;
        }
        if (applyAnswer(c, car, entry, i, wheels)) continue;
        setInt(c, 3, car); setInt(c, 4, entry);
        wc_enter(s_city.drive.step);
        callGame(c, kApplySlot, 0x003B79E4);
        wc_leave();
        if (i < kSlotMax) { s_city.way[i].wheelTime = 0.0f; s_city.way[i].steer = 1.0e9f; }
    }
    const int32_t lights = (int32_t)load32(t + T_LIGHTS + 4);
    for (int32_t i = 0; i < lights; i++) {
        const Addr rec = load32(t + T_LIGHTS) + 32u * (uint32_t)i, o = load32(load32(t + T_LIGHT_OBJ) + 4u * (uint32_t)i);
        if (load32(o + 0x2B8) == load32(rec + 8)) continue;
        setInt(c, 3, o); setInt(c, 4, load32(rec + 8)); setInt(c, 5, load32(rec + 0xC)); setInt(c, 6, load32(rec + 0x10));
        callGame(c, kLightState, 0x003B7A48);
    }
    main3Count(s_statApply, wheels, t_gameCalls - callsBefore);
}

void slotsHook(ppu_context* c, ppu_hook_body body)
{
    s_slotsHooked = true;
    const Addr t = argInt(c, 3);
    City& city = s_city;
    if (!wc_on() || city.manager != t || (!city.haveStep && !city.ranThisFrame)) { runOld(c, body, s_beforeSlots); return; }
    const uint64_t lr = c->lr;
    turnNearWheels(c, t, city.drive.dt);
    if (city.ranThisFrame) {
        if (s_pc) slotsRun(c, t);
        else { runOldWith(c, body, s_beforeSlots, city.drive.step); store8(t + T_JOB, 0xFF); }
        takeAnswers(t);
        city.ranThisFrame = false;
        city.haveStep = true;
    }
    showWay(t, city.drive.shown());
    c->lr = lr;
}

}   /* namespace */

void world_traffic_install()
{
    if (!groupOn(kS4cTrafficGroup)) return;
    s_pc = groupOn(kS4cRoadPcGroup);
    s_byTier = s_pc && groupOn(kS4cCarRateGroup);
    s_beforeTraffic = ppu_hook_get(kTraffic); ppu_hook_set(kTraffic, trafficHook);
    s_beforeSlots = ppu_hook_get(kSlots); ppu_hook_set(kSlots, slotsHook);
}

}   /* namespace game */
